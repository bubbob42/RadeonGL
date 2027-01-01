/*
 * coreint.h -- helpers shared by the core's files only.
 */

#ifndef CORE_COREINT_H
#define CORE_COREINT_H

#include "core.h"

/* floor(f) whichever way the compiler converts float to integer */
LONG  Core_Floor(double f);
/* [0, 1] -> 0..255, rounded, clamped */
ULONG Core_Unit255(float f);

/* Every texture the next draw reads is in use this epoch (a draw may
 * reuse a texture whose registers were emitted frames ago). */
void  Core_MarkTextures(struct Core *c, ULONG units);

/* The R200 primitive for a GL mode (a line loop is drawn as a strip). */
ULONG Vtx_HwPrim(ULONG mode);

/* The open packet is full in the middle of a primitive: close what can be
 * drawn, reopen with what the rest needs. Not static, so the compiler
 * keeps it out of the per-vertex path (inlined, it made every vertex save
 * eleven registers and a 148-byte frame). */
void  Vtx_Split(struct Core *c);

/* The upload cache forgets everything (array.c). */
void  UCache_Clear(struct Core *c);
ULONG Core_UFull(struct Core *c, ULONG next);    /* arraylit.c: UAlloc found no room */
void  Core_UDirtyFull(struct Core *c, ULONG pos, ULONG bytes);  /* arraylit.c: UDirty has no range left */
/* ucgrow.c (late): the cache's sizes */
#define UG_HEAP     1               /* a grow refused: no heap block that big */
#define UG_FASTRAM  2               /* ... no fast RAM for the mirror or the tables */
ULONG Core_UTables(struct Core *c, ULONG bytes);    /* entries, slots, ghosts for bytes: FALSE if refused */
void  Core_UTablesFree(struct Core *c);
void  Core_UMissed(struct Core *c, const ULONG *vh, const ULONG *ih, ULONG refused);
ULONG Core_UGrow(struct Core *c, ULONG full);       /* a grow, if one is due and there is room: TRUE if it grew */
/* R4, texview.c: glTexImage2D(GL_RGL_BITMAP_VIEW) into t (released
 * already), and a view's texture given back (from Release) */
void  Core_TexView(struct Core *c, struct CoreTex *t, LONG internal, LONG w, LONG h, const void *view);
void  Core_TexViewRelease(struct Core *c, struct CoreTex *t);

/* One step of the upload cache's two hashes (array.c, arraylit.c) */
#define UROL(v, n) (((v) << (n)) | ((v) >> (32 - (n))))
#define UMIX(a, b, x) ((a) = UROL(((a) ^ (x)) * 16777619UL, 16), (b) = UROL((b), 5) + (x))

/* The rare layouts of locked arrays, linked after everything hot
 * (arraylit.c): lit vertices into the stream, and their key under
 * GL_RGL_STATIC_ARRAYS_HINT. */
void  Core_PackLit(struct Core *c, ULONG *p, ULONG first, ULONG n, ULONG vd, ULONG units);
ULONG Core_StaticKey(struct Core *c, ULONG first, ULONG lcount, ULONG units, ULONG *h);

/* The longest prefix of n vertices that is a whole primitive of mode. */
ULONG Vtx_Whole(ULONG mode, ULONG n);

/* Wait for the GPU if texture t was drawn in the current epoch. */
void  Core_TexHazard(struct Core *c, struct CoreTex *t);

/* A fresh texture object's GL defaults. */
void  Tex_Defaults(struct CoreTex *t, ULONG name);

/* texrow.c (last): pixels into 16-bit storage two texels a dword.
 * Tex_RowWay: how, for a storage, a format and a type, 0 if not at all (then
 * texel by texel: tex13.c). Tex_Rows: h rows of w pixels that way, stride
 * bytes apart, to byte offset at of texture t, whose rows are pitch apart. */
ULONG Tex_RowWay(ULONG hwfmt, ULONG format, ULONG type, ULONG swap);
void  Tex_Rows(struct Core *c, struct CoreTex *t, ULONG way, ULONG at, ULONG pitch, ULONG w, ULONG h,
               const UBYTE *pixels, ULONG stride);
/* texture.c's upload (level l at x, y; source layout src, bpp bytes a pixel),
 * and the way to it: Tex_Upload takes 32-bit pixels into 16-bit storage */
#define TEX_SRC_RGBA    1           /* R G B A bytes */
#define TEX_SRC_ARGB32  8           /* native 0xAARRGGBB words */
void  Upload(struct Core *c, struct CoreTex *t, ULONG l, ULONG x, ULONG y, ULONG w, ULONG h, ULONG src,
             ULONG bpp, const UBYTE *pixels);
void  Tex_Upload(struct Core *c, struct CoreTex *t, ULONG l, ULONG x, ULONG y, ULONG w, ULONG h, ULONG src,
                 ULONG bpp, const UBYTE *pixels);

/* An object for name (created on first use), or NULL out of memory. */
struct CoreTex *Tex_Get(struct Core *c, ULONG name);

/* light_dirty bits beside the lights' own (0..7) */
#define LD_MATERIAL 0x100UL
#define LD_MODEL    0x200UL
#define LD_ALL      0x3ffUL

/* GL's initial lighting state (light.c, from Core_Init). */
void  Light_Defaults(struct Core *c);
/* R2E_TclDefaults wrote the lighting controls: their shadow takes the
 * defaults, and the lights, materials and model go out again (light.c). */
void  Light_Reset(struct Core *c);
/* The TCL lighting state that D_LIGHT asks for (hwstate.c's emit). */
void  Light_Emit(struct Core *c);
/* The modelview and its inverse transpose for the TCL, when lighting
 * needs them (hwstate.c's emit, with D_MATRIX). */
void  Light_Matrices(struct Core *c);

/* Texgen (texgen.c, texfinal.c, texproj.c): GL's defaults; the registers as R2E_TclDefaults left
 * them; the TCL's texgen state and matrices when D_TEXGEN asks (returns 1
 * when the units the TCL computes changed: the vertex format follows). */
void  Texgen_Defaults(struct Core *c);
void  Texgen_Forget(struct Core *c);
ULONG Texgen_Update(struct Core *c);
void  Core_TexmChanged(struct Core *c);     /* the active unit's texture matrix or texgen (texfinal.c) */
/* Units that divide by q (texproj.c). Format: what Hw_VertexFormat sends
 * besides, while fmt_more; Fmt1: SE_TCL_OUTPUT_VTX_FMT_1 for the units */
void  Proj_Format(struct Core *c, ULONG units);
ULONG Proj_Fmt1(struct Core *c, ULONG units);
void  Proj_Program(struct Core *c);         /* a vertex program goes on or off: Core_UpdateVnorm, too */
#define TG_ALL ((1UL << CORE_UNITS) - 1)    /* tg_look: every unit */
/* Vertices with a q (coord4.c) */
void  Coord4_Pointer(struct Core *c, LONG size, ULONG type, LONG stride, const void *p);
ULONG Coord4_ProgDw(struct Core *c, ULONG units);      /* Tex13_Dw for VProg_Prepare */
void  Coord4_Drawn(struct Core *c);         /* behind an array draw with q_in not 0 */
ULONG Coord4_Outputs(struct Core *c);       /* the coordinates the running program writes a w for */
void  Proj_Own(struct Core *c);             /* q_in or a texgen changed: q_gen (texproj.c) */
void  Proj_Planes(struct Core *c);          /* q_plane for the draw that begins */
void  Coord4_TexCoord2f(struct Core *c, float s, float t);
extern ULONG (*core_coord4_slots)(struct Core *c);     /* the library's, or NULL (tests): coord4.c */
void  Core_DrawElementsXBase(struct Core *c, ULONG mode, LONG count, ULONG type, const void *idx);  /* polymode.c */
void  Core_DrawArraysXBase(struct Core *c, ULONG mode, LONG first, LONG count);
/* polymode.c's private stream, dwords: a glBegin's state and a full packet,
 * CORE_STATE_MAX + 2 + CORE_SPLIT_VD_MAX x (CORE_IMMD_VERTS + 1) at most */
#define CORE_PM_DW 9216UL
/* Fog (fog.c): defaults; the shadows forgotten at D_INIT; the TCL's fog
 * mode bits for UCP_VERT_BLEND_CTL; what D_FOG asks for */
void  Fog_Defaults(struct Core *c);
void  Fog_Forget(struct Core *c);   /* fogfinal.c, with fog.c's part: ...Base */
void  Fog_Emit(struct Core *c);
void  Fog_ForgetBase(struct Core *c);
void  Fog_EmitBase(struct Core *c);
void  Fog_Lead(struct Core *c);     /* fogfinal.c: a clear while the card has the fog on */
#ifdef RGL_FOGPROBE
ULONG Fog_Color(struct Core *c);    /* PP_FOG_COLOR's value (hwvalid.h, FOGP_PP_GROUP) */
void  Fog_Ahead(struct Core *c);    /* the second round, ahead of a switch's PP_CNTL */
#endif
/* c->vnorm from lighting and the sphere maps (texgen.c) */
void  Core_UpdateVnorm(struct Core *c);
/* Core_SetStateHook's function, or NULL (texgen.c) */
extern CoreStateHook core_state_hook;
void VProg_Update(struct Core *c, struct CoreVPState *s, ULONG force);    /* vpfinal.c: a program on or off */
/* The x_ fields from lighting, fog, texgen, line width (light.c) */
void  Core_Extras(struct Core *c);
/* Validate's rare part: lighting, texgen, fog, an environment colour alone
 * (texfinal.c); d back, with D_VTXFMT when the units the TCL computes changed */
ULONG Hw_Rare(struct Core *c, ULONG d);
/* A function of n + 2 bytes, never called, in the place of one that went to
 * a module linked behind everything: what follows it stays in its cache sets */
#ifdef __GNUC__
#define CORE_FILL(name, n) \
    static void __attribute__((used, noinline)) name(void) { __asm__ volatile (".skip " #n); }
#define CORE_FILL0(name) \
    static void __attribute__((used, noinline)) name(void) { }     /* two bytes */
/* ... among the functions that GCC puts into .text.unlikely (array.c's small
 * static ones, ULook and PackFast too): there CORE_FILL is in the wrong one */
#define CORE_FILL_UNLIKELY(name, n) \
    static void __attribute__((used, noinline, cold)) name(void) { __asm__ volatile (".skip " #n); }
#else
#define CORE_FILL(name, n)
#define CORE_FILL0(name)
#define CORE_FILL_UNLIKELY(name, n)
#endif

/* RB3D_PLANEMASK for glColorMask's bits in a colour format (hwstate.c). */
ULONG Core_PlaneMask(ULONG format, ULONG m);

/* Errors that a call inside glBegin/glEnd must raise. */
#define IN_BEGIN(c) ((c)->prim != CORE_NO_PRIM)

/* Mark everything a texture unit change can touch. */
#ifdef RGL_PROBES
extern ULONG Texgen_FixUnits;      /* texgen.c, RadeonGLTexgenFix (r2emit.h: the probes) */
#define DIRTY_UNIT(c, u) ((c)->dirty |= (D_TEX0 << (u)) | D_COMBINE | D_PPCNTL \
                                       | (Texgen_FixUnits ? D_TEXGEN : 0UL))
#else
#define Texgen_FixUnits 0UL
#define DIRTY_UNIT(c, u) ((c)->dirty |= (D_TEX0 << (u)) | D_COMBINE | D_PPCNTL)
#endif

#endif /* CORE_COREINT_H */
