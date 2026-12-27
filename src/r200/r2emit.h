/*
 * r2emit.h -- R200 command packets: register writes, TCL constants, the
 * draw packets and the fence.
 *
 * Every function writes one complete packet sequence into a struct R2Cs
 * (r2cs.h) or nothing at all, and returns R2_OK or the stream's error.
 * Layouts follow Mesa 21.3 r200 (r200_cmdbuf.c, r200_state_init.c,
 * r200_blit.c) and Linux 6.6 r100.c; the packet checker (r2check.h) is
 * the second, independent reading of the same rules.
 *
 * Values that the GPU reads as data -- vertices, matrices, indices -- go
 * through R2_OUT like every other dword, so they land in VRAM in the
 * stream's byte order. Index pairs are packed (second << 16) | first:
 * the GPU reads the low half of a little-endian dword first (Mesa
 * EMIT_TWO_ELTS).
 */

#ifndef R2EMIT_H
#define R2EMIT_H

#include <exec/types.h>
#include "r2cs.h"

/* --- Plain register writes ------------------------------------------------- */

LONG R2E_Reg(struct R2Cs *cs, ULONG reg, ULONG val);

/* The CP waits until crtc's beam (0: CRTC, 1: CRTC2) is outside lines
 * start..end-1 -- for the whole screen, its vertical blank. The present's
 * vertical sync (xf86-video-ati 6.14.6 RADEONWaitForVLine, pre-AVIVO). The
 * caller makes sure that CRTC runs: a stopped one never lets the CP go. */
LONG R2E_WaitVline(struct R2Cs *cs, ULONG crtc, ULONG start, ULONG end);

/* n values to n consecutive registers starting at reg (1 <= n <= 0x4000). */
LONG R2E_Regs(struct R2Cs *cs, ULONG reg, ULONG n, const ULONG *vals);

/* n values, all to the one register reg (ONE_REG_WR). */
LONG R2E_RegOne(struct R2Cs *cs, ULONG reg, ULONG n, const ULONG *vals);

/* Exactly ndw dwords of filler. With skip_ok, two or more are ONE type-3
 * NOP whose payload is skipped and never written; otherwise (and for a
 * single dword) one PACKET2 per dword. */
LONG R2E_Nop(struct R2Cs *cs, ULONG ndw, ULONG skip_ok);

/* --- TCL constant memory --------------------------------------------------- */

/* n dwords (a multiple of 4) into vector memory from vector addr on,
 * after a TCL state flush (Mesa OUT_VEC). */
LONG R2E_Vectors(struct R2Cs *cs, ULONG addr, ULONG n, const ULONG *vals);

/* n dwords into scalar memory from addr on (Mesa OUT_SCL). */
LONG R2E_Scalars(struct R2Cs *cs, ULONG addr, ULONG n, const ULONG *vals);

/* A GL matrix (16 floats, column-major as OpenGL keeps it) into the
 * vector slot vec (R_VS_MATRIX_*): the TCL unit takes it row by row
 * (Mesa upload_matrix). */
LONG R2E_Matrix(struct R2Cs *cs, ULONG vec, const float *m);

/* --- State blocks (values: Mesa r200InitState) ------------------------------ */

/* Vertex assembly and TCL: TCL on, viewport transform on, the default
 * matrix selection and input vector addresses, lighting off, clip space
 * user planes, the guard band. The vertex fetcher swaps (VC_32BIT_SWAP)
 * exactly when the stream does not (cs->swap clear: choice b). */
LONG R2E_TclDefaults(struct R2Cs *cs);

/* THE R200 HANG's fix (docs/audit-2026-11-24-r200-hang.md), set from the
 * environment at context open (cardwait.c Card_ReadSwitches). The release
 * sends its waits from compat.c Compat_HangWait, before a state block and
 * only while blending is on or was since the engine was last idle; the
 * probe build (RGL_PROBES) keeps the night's forms inside ValidateOnce:
 *   R2E_PpWait   (RadeonGLPpWait, default on; 0 off) WAIT_UNTIL 3D_IDLE
 *                when a texture unit is switched (RGL_PROBES: before the
 *                PP_CNTL write, with or without blending; 1-5 pick the
 *                night's bit sets, R2E_PpWaitMask)
 *   R2E_PpWaitNoClean (RGL_PROBES, RadeonGLPpWaitNoClean, default 1):
 *                WAIT_3D_IDLE, not IDLECLEAN (GLMix w6: idle is enough)
 *   R2E_PpWaitBlend (RGL_PROBES, RadeonGLPpWaitBlend=1): only after
 *                blending since the engine was last idle (0 hangs too, the
 *                same GLQuake speed; the release keeps the wider wait)
 * R2E_BlendMtWait (RadeonGLBlendWait, default 1; 0 off): WAIT_UNTIL 3D_IDLE
 * at the head of every state block sent while blending is on (or was, since
 * the engine was last idle) and unit 1 textures -- Pelt, 6 shells, 1500
 * frames: the unit wait alone 31 hangs; a wait before the TCL uploads or
 * before PP_MISC at the shell boundary: 0 each. The general rule: no state
 * change between blended multi-texture draws while their pixels are in
 * flight (ATI and Mesa resend the texture registers with every state block
 * and so wait implicitly). GLQuake never blends with two units: no cost. */
extern ULONG R2E_PpWait;
extern ULONG R2E_BlendMtWait;
#ifdef RGL_PROBES
extern const ULONG R2E_PpWaitMask[8];   /* 1 TEX_1|ALPHA, 2 TEX_1, 3 ALPHA, 4 any TEX_n, 5 any change */
extern ULONG R2E_PpWaitNoClean;
extern ULONG R2E_PpWaitBlend;
#define R2E_PPWAIT_MASK(n) R2E_PpWaitMask[(n) & 7]
#else
#define R2E_PpWaitNoClean 1UL
#define R2E_PpWaitBlend 0UL
#define R2E_PPWAIT_MASK(n) R_TEX_ENABLE_MASK   /* any texture unit (r200reg.h) */
#endif

/* The night's probe switches (branches hang-watchdog, hang-probe; the
 * results are in the audit), compiled in only with RGL_DEFS=-DRGL_PROBES:
 * in the release they cost GLQuake ~2% through the hot code's layout
 * (ValidateOnce +1.5 KB, MEASURED 2026-11-25), so there they are constant
 * 0 and the code they guard compiles away.
 * R2E_TclFlushOn (RadeonGLTclFlush=1): SE_TCL_STATE_FLUSH before every
 * SE_VAP_CNTL write, as the UMS DRM (radeon_state.c:182-187) and Mesa's
 * doom3 note (r200_state.c:1954); R2E_TamDebug (RadeonGLTamDebug=N, 0 =
 * untouched): PP_TAM_DEBUG3 = N with the raster defaults (Mesa's texture
 * cache LRU hang workaround writes 6, r200_texstate.c:1576-1620).
 *   R2E_NoDedup  (RadeonGLNoDedup=1)  every enabled unit's texture registers
 *                written again whenever PP_CNTL changes (DRI CVS 2002-07-03
 *                "fix q3 hang": both units' state whenever any unit is on)
 *   R2E_TexFlush (RadeonGLTexFlush=1) after a texture image changes, PP_MISC
 *                and the enabled units' TXOFFSET written again (ATI
 *                __R200FlushTexelCache, Mesa 99e0236046)
 *   R2E_Tc4      (RadeonGLTc4=1)      4 texture coordinates out of TCL per
 *                unit with TEXCOORD_PROJ (Mesa r200_texstate.c:1386/1429,
 *                keithw 2002-08-12 "always output size 4 textures")
 *   R2E_TexDirty set by the TexImage/TexSubImage paths for R2E_TexFlush
 *   R2E_TclWait  (RadeonGLTclWait=1)  WAIT_UNTIL 3D_IDLE before every TCL
 *                vector and scalar upload
 *   R2E_MiscWait (RadeonGLMiscWait=1) WAIT_UNTIL 3D_IDLE before every
 *                PP_MISC write (the alpha reference and function)
 *   R2E_SepBlend (RadeonGLSepBlend=1) Mesa's blending: SEPARATE_ALPHA_ENABLE
 *                whenever blending is on, BLENDCNTL ONE/ZERO, the factors in
 *                ABLENDCNTL and CBLENDCNTL (r200_state.c r200_set_blend_state) */
#ifdef RGL_PROBES
extern ULONG R2E_TclFlushOn;
extern ULONG R2E_TamDebug;
extern ULONG R2E_TclWait;
extern ULONG R2E_MiscWait;
extern ULONG R2E_NoDedup;
extern ULONG R2E_TexFlush;
extern ULONG R2E_Tc4;
extern ULONG R2E_TexDirty;
extern ULONG R2E_SepBlend;
LONG R2E_VapCntl(struct R2Cs *cs, ULONG val);
#else
#define R2E_TclFlushOn 0UL
#define R2E_TamDebug 0UL
#define R2E_TclWait 0UL
#define R2E_MiscWait 0UL
#define R2E_NoDedup 0UL
#define R2E_TexFlush 0UL
#define R2E_Tc4 0UL
#define R2E_SepBlend 0UL
#define R2E_VapCntl(cs, val) R2E_Reg((cs), R_SE_VAP_CNTL, (val))
#endif

/* 2026-12-27, branch fog-switch: glEnable or glDisable(GL_FOG) between two
 * small draws is lost on the card now and then (Hamiller, GLVPLarge scene x
 * 15 of 369 switches, GLFogSw up to 10 of 100: every draw up to the next
 * switch kept the old state; the alpha test, a texture, the light and the
 * clip planes were right). The fix: src/core/fogfinal.c. Probes, only with
 * RGL_DEFS=-DRGL_FOGPROBE, which leaves the fix out; RadeonGLFogProbe=n,
 * read at the context's open (cardwait.c). The first round, a sum; they
 * act when PP_CNTL's FOG_ENABLE changes, 1 and 8 at any change of the TCL's
 * fog bits. MEASURED 2026-12-27: 4, 32 and 1024 cure the switch, no other:
 *     1  SE_TCL_STATE_FLUSH ahead of UCP_VERT_BLEND_CTL
 *     2  the fog vector again with every switch on (R2E_Vectors flushes
 *        ahead of each vector anyway, as Mesa does)
 *     4  WAIT_UNTIL 3D_IDLE ahead of the whole state block
 *     8  UCP_VERT_BLEND_CTL again behind the vectors
 *    16  PP_CNTL twice
 *    32  PP_MISC and PP_FOG_COLOR ahead of PP_CNTL, as Mesa and ATI send them
 *    64  RB3D_CNTL behind PP_CNTL, as Mesa and ATI
 *   128  PP_CNTL again as the last register ahead of the draw
 *   256  SE_TCL_STATE_FLUSH ahead of the vertex format
 *   512  and all this at every change of PP_CNTL, not only the fog's (128 and
 *        256 need a new vertex format: the alpha test brings none)
 *  1024  WAIT_UNTIL 3D_IDLE and PP_CNTL again behind the fog vector
 * The second round, one of them at a time, and what was wrong with it. At a
 * change of the fog's colour while the fog stays on (GLFogSw c, of 4000; the
 * release, PP_FOG_COLOR alone: 181 and 175):
 *  2001  PP_MISC, PP_FOG_COLOR, PP_CNTL      none
 *  2002  PP_MISC, PP_FOG_COLOR               159
 *  2003  PP_FOG_COLOR, PP_CNTL               some (GLFogSw's text was lost)
 *  2004  PP_FOG_COLOR twice                  173
 * at the switch (a, b, x; the release: 300):
 *  2005  PP_MISC, PP_CNTL                    333
 *  2006  PP_FOG_COLOR, PP_CNTL               283
 *  2008  PP_CNTL, then PP_MISC, PP_CNTL behind the block (the fix's place)
 *                                            none
 *  2009  PP_CNTL, then PP_FOG_COLOR, PP_CNTL behind the block
 *                                            none
 * at both:
 *  2007  the fix itself, clears included     none
 *  2010  four empty packets ahead: is it only the time?
 *                                            297 and 143, it is not */
#ifdef RGL_FOGPROBE
#define FOGP_FLUSH_UCP  1UL
#define FOGP_VECTOR     2UL
#define FOGP_WAIT       4UL
#define FOGP_UCP_AGAIN  8UL
#define FOGP_PP_TWICE   16UL
#define FOGP_PP_GROUP   32UL
#define FOGP_PP_RB3D    64UL
#define FOGP_PP_LAST    128UL
#define FOGP_FLUSH_FMT  256UL
#define FOGP_ANY_PP     512UL
#define FOGP_FIX        1024UL
#define FOGP_MODES      2000UL          /* from here on the second round: R2E_FogMode = n - 2000 */
#define FOGM_COL_GROUP  1UL
#define FOGM_COL_MISC   2UL
#define FOGM_COL_CNTL   3UL
#define FOGM_COL_TWICE  4UL
#define FOGM_SW_MISC    5UL
#define FOGM_SW_COLOR   6UL
#define FOGM_FIX        7UL
#define FOGM_SW_MISC_B  8UL
#define FOGM_SW_COLOR_B 9UL
#define FOGM_FILL       10UL
#define FOGP_FOG_ENABLE 0x00400000UL    /* PP_CNTL */
#define FOGP_UCP_FOG    (3UL << 8)      /* UCP_VERT_BLEND_CTL: the fog mode */
extern ULONG R2E_FogProbe;
extern ULONG R2E_FogMode;
extern ULONG R2E_FogUcp;                /* the fog mode as last written */
extern ULONG R2E_FogPend;               /* the fog switched since the last vertex format */
extern ULONG R2E_FogSwitches;           /* how often it did, for the log (512: PP_CNTL) */
extern ULONG R2E_FogExtra;              /* what the probes wrote */
#endif

/* Rasteriser, pixel pipe and render backend: GL defaults (depth LESS +
 * write, blend ONE/ZERO, alpha test off, no culling, scissor on,
 * perspective-correct texturing, all planes written), combiner stages 0
 * and 1 passing the diffuse colour. RB3D_CNTL, PP_CNTL and the targets
 * are the state layer's. */
LONG R2E_RasterDefaults(struct R2Cs *cs);

/* The R200's setup engine takes window y coordinates below 2048 only
 * (MEASURED 2026-12-16, A4000D, Radeon 9200: in a 1280 x 2048 target -- the
 * 1x2 supersampling of a 1280 x 1024 screen -- the clear, a rectangle to
 * y = 2048, cleared nothing, and triangles that reached the bottom edge
 * wrapped into long slivers; with the corner at 2047.75 the clear works).
 * x is not limited there: a 2048 x 1536 target (2x2 of 1024 x 768) drew
 * right to its last column with x = 2048, clear included. A target 2048
 * rows high -- supersampling at 1024 rows, a 2048 framebuffer object -- is
 * drawn squeezed into rows 0 .. R2E_COORD_MAX: a quarter pixel at the
 * bottom edge, no pixel centre lost. */
#define R2E_COORD_MAX   2047.75f

/* GL viewport x, y, w, h (lower-left origin) and depth range zn..zf, for
 * a target fb_height pixels high (the R200 counts rows from the top). A
 * target 2048 rows high goes through Core_ViewportFit (clrfinal.c). */
LONG R2E_Viewport(struct R2Cs *cs, float x, float y, float w, float h,
                  float zn, float zf, ULONG fb_height);

/* Scissor rectangle in target pixels, top-left origin, both corners
 * INCLUSIVE (RE_TOP_LEFT, RE_WIDTH_HEIGHT as Mesa uses them). */
LONG R2E_Scissor(struct R2Cs *cs, ULONG x1, ULONG y1, ULONG x2, ULONG y2);

/* Colour target: GPU address (16-byte aligned; 2 KB when tiled), pitch in
 * pixels (a multiple of 8), pitch flags (R_COLOR_TILE_ENABLE ...). */
LONG R2E_ColorTarget(struct R2Cs *cs, ULONG gpu, ULONG pitch_px, ULONG flags);

/* Depth target: GPU address, pitch in pixels (a multiple of 8). */
LONG R2E_DepthTarget(struct R2Cs *cs, ULONG gpu, ULONG pitch_px);

/* One texture unit's registers, as the state layer computed them. */
struct R2Tex
{
    ULONG filter;     /* PP_TXFILTER */
    ULONG format;     /* PP_TXFORMAT */
    ULONG format_x;   /* PP_TXFORMAT_X */
    ULONG size;       /* PP_TXSIZE (NPOT) */
    ULONG pitch;      /* PP_TXPITCH (NPOT) */
    ULONG multi;      /* PP_TXMULTI_CTL */
    ULONG offset;     /* PP_TXOFFSET: GPU address | swap and tiling bits */
};

LONG R2E_Texture(struct R2Cs *cs, ULONG unit, const struct R2Tex *t);

/* Combiner stage (0..7): TXCBLEND, TXCBLEND2, TXABLEND, TXABLEND2. */
LONG R2E_Combiner(struct R2Cs *cs, ULONG stage, ULONG cblend, ULONG cblend2,
                  ULONG ablend, ULONG ablend2);

/* Input vertex format (SE_VTX_FMT_0/1), TCL output format and component
 * selection. */
LONG R2E_VertexFormat(struct R2Cs *cs, ULONG fmt0, ULONG fmt1,
                      ULONG out0, ULONG out1, ULONG compsel);

/* Dwords one vertex of format fmt0/fmt1 takes (Linux r200_get_vtx_size_0
 * and _1). */
ULONG R2E_VtxDwords(ULONG fmt0, ULONG fmt1);

/* --- Draws -------------------------------------------------------------------
 *
 * cntl is the draw's control dword without the walk and the vertex count:
 * a primitive (R_VF_PRIM_*) | R_VF_COLOR_ORDER_RGBA | R_VF_TCL_OUTPUT_VTX_ENABLE
 * (when TCL is on). The functions add the walk and the count.
 */

/* Most vertices one 3D_DRAW_IMMD_2 packet carries at vtx_dw dwords each. */
#define R2E_IMMD_MAX_VERTS(vtx_dw)  (0x3fffUL / (vtx_dw))

/* Open an immediate packet for up to max_verts vertices of vtx_dw dwords:
 * returns where the first vertex goes. The caller stores vertex dwords
 * there with R2_OUT and hands the end pointer to R2E_ImmdClose. Nothing
 * else may be emitted in between. */
ULONG *R2E_ImmdOpen(struct R2Cs *cs, ULONG vtx_dw, ULONG max_verts);

/* Close it: header and control dword are written now. A packet with no
 * vertex leaves no trace. */
LONG R2E_ImmdClose(struct R2Cs *cs, ULONG *vend, ULONG cntl);

/* The same for a caller that knows its vertex count (no division: a
 * 32-bit DIVU costs 38 cycles on the 060, and glEnd paid two). */
LONG R2E_ImmdCloseN(struct R2Cs *cs, ULONG nverts, ULONG cntl);

/* Open, copy nverts vertices from data (host order) and close. */
LONG R2E_Immd(struct R2Cs *cs, ULONG cntl, ULONG vtx_dw, ULONG nverts,
              const ULONG *data);

/* One vertex array (AOS): components per vertex and stride, both in
 * dwords, and the GPU address of the first vertex. */
struct R2Aos
{
    ULONG comps;
    ULONG stride;
    ULONG gpu;
};

#define R2E_MAX_AOS 12      /* SE_VTX_AOS_ADDR0..11 (Mesa r200_reg.h) */

LONG R2E_LoadVbpntr(struct R2Cs *cs, ULONG n, const struct R2Aos *aos);

/* nverts vertices straight from the arrays. */
LONG R2E_DrawVbuf(struct R2Cs *cs, ULONG cntl, ULONG nverts);

/* nidx 16-bit indices at idx_gpu (4-byte aligned) into arrays that hold
 * array_verts vertices (written to SE_VF_MAX_VTX_INDX first, as Mesa
 * does). */
LONG R2E_DrawIndexed(struct R2Cs *cs, ULONG cntl, ULONG nidx, ULONG idx_gpu,
                     ULONG array_verts);

/* --- Sync ------------------------------------------------------------------- */

/* Flush the colour and depth caches, wait for the 2D and 3D engines to be
 * idle and clean, then write seq to scratch_reg (Linux
 * r100_fence_ring_emit without the HDP flush and the interrupt). */
LONG R2E_Fence(struct R2Cs *cs, ULONG scratch_reg, ULONG seq);

#define R2E_FENCE_DWORDS 8

#endif /* R2EMIT_H */
