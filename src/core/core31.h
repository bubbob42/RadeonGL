/*
 * core31.h -- the core's minigl.library 31 calls (core31.c)
 */
#ifndef CORE_CORE31_H
#define CORE_CORE31_H

#include "core.h"
#include "gl31.h"

/* M1: texture parameters as floats and vectors, their queries, the palette's
 * sub-table and its queries. A query returns how many values went into v
 * (at most 4), 0 with the error said. */
void  Core31_TexParameterf(struct Core *c, ULONG target, ULONG pname, float param);
void  Core31_TexParameterfv(struct Core *c, ULONG target, ULONG pname, const float *params);
void  Core31_TexParameteriv(struct Core *c, ULONG target, ULONG pname, const LONG *params);
ULONG Core31_GetTexParameter(struct Core *c, ULONG target, ULONG pname, float *v);
void  Core31_ColorSubTable(struct Core *c, ULONG target, LONG start, LONG count, ULONG format,
                           ULONG type, const void *data);
void  Core31_GetColorTable(struct Core *c, ULONG target, ULONG format, ULONG type, void *table);
ULONG Core31_GetColorTableParameter(struct Core *c, ULONG target, ULONG pname, float *v);

/* The pixel store (glPixelStorei) describes the program's images. For an
 * image of the library's own Core31_StorePlain sets GL's defaults, but rows
 * without padding, both ways, and Core31_StoreBack the program's again. */
struct CoreStore
{
    ULONG v[13];
};
void  Core31_StorePlain(struct Core *c, struct CoreStore *s);
void  Core31_StoreBack(struct Core *c, const struct CoreStore *s);
/* A bit image (glBitmap, glPolygonStipple) w wide at p as the pixel store's
 * values lay it out: where its first row is, the bytes to the next and the
 * first pixel's place in it, for CORE31_BIT (GL 1.1 3.6.3, 3.6.4) */
const UBYTE *Core31_BitRows(const UBYTE *p, ULONG w, ULONG align, ULONG row, ULONG skip_px, ULONG skip_rows,
                            ULONG *stride, ULONG *bit);
#define CORE31_BIT(row, x, lsb) \
    (((ULONG) (row)[(x) >> 3] >> ((lsb) ? ((x) & 7) : 7 - ((x) & 7))) & 1)
/* The program's image as the unpack state lays it out, w x h pixels of bpp
 * bytes in elements of s bytes, copied into rows of a multiple of pad bytes
 * (1, 4), GL_UNPACK_SWAP_BYTES applied: a buffer of *size bytes for
 * c->env.free, NULL without memory (no GL error said) */
UBYTE *Core31_Rows(struct Core *c, ULONG w, ULONG h, ULONG bpp, ULONG s, ULONG pad, const void *pixels,
                   ULONG *size);

/* M3: the logic op, the polygon stipple, user clip planes (their state in a
 * side list, freed by Core31_Free). Core31_Enable / _IsEnabled: 1 when the
 * cap is theirs (glEnable's unknown-cap path, tex13.c), 0 to say nothing.
 * Core31_Active: one of them is on -- the library sends draws through
 * Core31_Prep first (validate, then their registers). */
void  Core31_Free(struct Core *c);
ULONG Core31_Active(struct Core *c);
ULONG Core31_Enable(struct Core *c, ULONG cap, ULONG on);
ULONG Core31_IsEnabled(struct Core *c, ULONG cap, ULONG *on);
void  Core31_LogicOp(struct Core *c, ULONG op);
ULONG Core31_LogicOpMode(struct Core *c);
void  Core31_PolygonStipple(struct Core *c, const UBYTE *mask);
void  Core31_GetPolygonStipple(struct Core *c, UBYTE *mask);
void  Core31_ClipPlane(struct Core *c, ULONG plane, const double *eq);
void  Core31_GetClipPlane(struct Core *c, ULONG plane, double *eq);
LONG  Core31_Prep(struct Core *c);
ULONG Core31_ReCntl(struct Core *c);

/* After a sub-image through texture.c (GLQuake's lightmaps) or
 * glCopyTexSubImage2D: the units drawing the active unit's texture send
 * TXOFFSET again, which drops the R200's texel cache */
void  Core31_SubImaged(struct Core *c);

/* M5: S3TC (DXT1, DXT3, DXT5) compressed textures, powers of two; a
 * compressed texture is one tex13.c stores and refuses texel uploads to */
ULONG Core31_IsCompressed(const struct CoreTex *t);
void  Core31_CompressedTexImage2D(struct Core *c, ULONG target, LONG level, ULONG internal, LONG w, LONG h,
                                  LONG border, LONG size, const void *data);
void  Core31_CompressedTexSubImage2D(struct Core *c, ULONG target, LONG level, LONG x, LONG y, LONG w, LONG h,
                                     ULONG format, LONG size, const void *data);

/* M6: 3D textures, powers of two up to CORE31_MAX_3D. Their slices are
 * stored one above the other as a 2D texture of w x (h * depth) (the R200's
 * layout of level 0, and GL's of the client's image): core31.c calls
 * tex13.c's 2D uploads with CORE31_VOL_TARGET, which names the active
 * unit's 3D binding there and nowhere else (no GL enum: GL_TEXTURE_3D's
 * value with bit 16 set). Level 0 only: glTexImage3D of a higher level is
 * taken and dropped, mipmapped minification samples level 0. The default
 * 3D texture (name 0) is the 2D one's object: glTexImage3D needs a name.
 * Core31_VolRegs: TXFORMAT's height and TXFORMAT_X's depth, volume filter
 * (the mag filter, Mesa r200_tex.c) and r's wrap (Tex13_TexRegs). */
#define CORE31_VOL_TARGET 0x1806FUL
#define CORE31_MAX_3D     256
void  Core31_VolRegs(const struct CoreTex *t, struct R2Tex *r);
void  Core31_TexImage3D(struct Core *c, ULONG target, LONG level, LONG internal, LONG w, LONG h, LONG d,
                        LONG border, ULONG format, ULONG type, const void *pixels);
void  Core31_TexSubImage3D(struct Core *c, ULONG target, LONG level, LONG x, LONG y, LONG z, LONG w, LONG h,
                           LONG d, ULONG format, ULONG type, const void *pixels);

/* M4: stencil, 8 bits beside 24 of depth (Z24S8) in a buffer the core takes
 * from its VRAM heap when the library asks (Core31_Z24, after a program's
 * first stencil call): until then a context keeps the card's Z16 buffer and
 * GLQuake's code. From then on every validate takes the wide copy, whose
 * Core31_Validate24 (core.h) points the target at the buffer and sends the
 * 24-bit format and the stencil registers -- for every draw, display lists'
 * and GLU's too (0.71; 0.70 sent them around rgltable.c's hooks alone).
 * Core31_Z24On points the target at the buffer before a clear (again after
 * a rebase or a resize: then the buffer anew), 0 without one.
 * Core31_ClearZst: the clear's ZSTENCILCNTL in a Z24S8 context (clrfinal.c),
 * STENCILREFMASK sent, STENCIL_ENABLE added to *rb3d when stencil is
 * cleared. Core31_StencilCap: glEnable/glDisable(GL_STENCIL_TEST) came
 * (lib/rglsmooth.c): the blocks again. */
void  Core31_StencilFunc(struct Core *c, ULONG func, LONG ref, ULONG mask);
void  Core31_StencilOp(struct Core *c, ULONG fail, ULONG zfail, ULONG zpass);
void  Core31_StencilMask(struct Core *c, ULONG mask);
void  Core31_ClearStencil(struct Core *c, LONG s);
ULONG Core31_StencilWanted(struct Core *c);
ULONG Core31_Z24(struct Core *c);
ULONG Core31_Z24On(struct Core *c);
ULONG Core31_Z24Bytes(struct Core *c);
ULONG Core31_ClearZst(struct Core *c, ULONG mask, ULONG *rb3d);
void  Core31_StencilCap(struct Core *c);
void  Core31_Post(struct Core *c);
ULONG Core31_StencilQuery(struct Core *c, ULONG pname, float *v);

/* M8: framebuffer objects. Core31_FboFormat: the RB3D colour format a
 * texture level is drawn into (ARGB8888, RGB565, ARGB1555, ARGB4444; 0: not
 * renderable, or no such level), its size. Core31_FboOn: draws into that
 * level, depth into the Z16 buffer at heap offset zoff, pitch zpitch pixels
 * (~0: none -- one of the core's, its test off); the window's target kept
 * to come back to. Core31_FboOff: back, the texture flushed out of the
 * destination cache, its units retake it. Drawn upright (Core31_Prep);
 * Core31_ClearFbo: the clear's scissor box likewise (clrfinal.c). */
ULONG Core31_FboFormat(struct Core *c, ULONG tex, ULONG level, ULONG *w, ULONG *h);
ULONG Core31_FboOn(struct Core *c, ULONG tex, ULONG level, ULONG zoff, ULONG zpitch);
void  Core31_FboOff(struct Core *c);
ULONG Core31_FboBound(struct Core *c);
/* The window target's pixels a program's pixel in x and y (lib/rglss.c's
 * supersampling; set at the library's start, NULL: 1 and 1). Viewport,
 * scissor box, line width and point size are kept in the target's pixels: an
 * object's are the program's own, so FboOn and FboOff convert them. */
extern void (*core31_units)(struct Core *c, ULONG *rx, ULONG *ry);
/* Those four, from a target with ox x oy pixels a program's to one with
 * nx x ny (rglss.c: a resize that changed the supersampling) */
void  Core31_Rescale(struct Core *c, ULONG ox, ULONG oy, ULONG nx, ULONG ny);
void  Core31_ClearFbo(struct Core *c);
/* Core31_FboRead: glReadPixels and the copies into textures read the bound
 * framebuffer object, not the window (EXT_framebuffer_object 4.3). Rows
 * [y0, y1) of columns [x0, x1) of its level -- inside it: the caller clamps
 * to c->target, the level's while one is bound -- upright (row 0 is GL's
 * y 0), each to fn as 0xAARRGGBB in buf (x1 - x0 longwords), once the card
 * has drawn it and written it out of the destination cache. fn runs inside
 * the heap's lock: no I/O. 1: read; 0: none bound, outside the level, or
 * the heap out of reach (fn never called). */
ULONG Core31_FboRead(struct Core *c, LONG x0, LONG x1, LONG y0, LONG y1, ULONG *buf,
                     void (*fn)(APTR ud, LONG row, const ULONG *argb), APTR ud);

/* M10: the accumulation buffer, in fast RAM: 16 bits a channel, 1.0 =
 * CORE31_ACC_ONE (values -2 .. 2), the window's size in the program's pixels
 * (made anew for another size, zeros). Core31_AccumArea: the pixels an operation touches
 * -- the scissor box when on, else the target -- 0 when none. glClear's
 * GL_ACCUM_BUFFER_BIT: clrfinal.c calls Core31_AccumClear. */
#define CORE31_ACC_ONE 16384
void  Core31_ClearAccum(struct Core *c, float r, float g, float b, float a);
WORD *Core31_AccumBuf(struct Core *c, ULONG *w, ULONG *h);
ULONG Core31_AccumArea(struct Core *c, LONG *x, LONG *y, LONG *w, LONG *h);
void  Core31_AccumClear(struct Core *c);

/* M9: vertex blending (GL_ARB_vertex_blend, the TCL's) and the matrix
 * palette (GL_ARB_matrix_palette, on the CPU). Core31_VbMatrixMode: 1 when
 * mode is M9's (MODELVIEWn_ARB, MATRIX_PALETTE_ARB), else 0 after the
 * modelview's own stack is back -- the core's glMatrixMode then. The caps
 * through Core31_Enable. Core31_VbOn: 0 no blend, 1 the TCL's, 2 the CPU's.
 * The collector, while Core31_VbOn: Core31_VbBegin for glBegin (or an array
 * draw), Core31_VbRoom before every vertex the core packs (w, ix: this
 * vertex's weights and matrix indices, NULL the current ones),
 * Core31_VbEnd draws. Core31_VbQuery: glGet's M9 values (how many, 0 not
 * M9's); the weight and index arrays are the library's. */
#define CORE31_VB_UNITS 4           /* GL_MAX_VERTEX_UNITS_ARB: the R200's (ATI's fglrx) */
#define CORE31_PALETTE  64          /* GL_MAX_PALETTE_MATRICES_ARB */
ULONG Core31_VbMatrixMode(struct Core *c, ULONG mode);
ULONG Core31_VbMatrixModeOf(struct Core *c);
ULONG Core31_VbSelected(struct Core *c);
void  Core31_VertexBlend(struct Core *c, LONG count);
void  Core31_Weights(struct Core *c, LONG size, const float *w);
void  Core31_CurrentPalette(struct Core *c, LONG index);
void  Core31_MatrixIndices(struct Core *c, LONG size, const ULONG *ix);
ULONG Core31_VbOn(struct Core *c);
/* 2026-12-27: Core31_Prep for the draws the library's table does not send: a
 * display list's runs of arrays (1: draw it vertex by vertex, else its
 * registers are out), a quadric's glBegin and glEnd */
ULONG Core31_RunPrep(struct Core *c);
void  Core31_BeginX(struct Core *c, ULONG mode);
void  Core31_EndX(struct Core *c);
/* 2026-12-13: 1 from the first record of a context's minigl 31 state
 * (logic op, stipple, clip planes, stencil, FBO, accumulation, vertex
 * blending) or element buffer bind in any task; until then V31_Want and
 * V31_Aim return at once (both answer nothing without one), so a program
 * that toggles lighting per draw -- rgltable.c's state hook each time --
 * does not pay for their lookups (the Car Showroom). The test sits in
 * rgl31.c, linked last: rgltable.c keeps its size (cardflip.o's place). */
extern ULONG core31_tab_used;
/* The library's answer to glEnable or glDisable of GL_TEXTURE_CUBE_MAP and
 * GL_TEXTURE_3D (tex13.c calls Core31_TexR): from now on r matters, so
 * glTexCoord2f must set it to 0 (lib/rgl31.c) */
extern void (*core31_tex_r)(struct Core *c);
void Core31_TexR(struct Core *c);
ULONG Core31_VbQuery(struct Core *c, ULONG pname, float *v);
void  Core31_VbProbe(struct Core *c, ULONG bits);
void  Core31_VbBegin(struct Core *c, ULONG mode);
void  Core31_VbRoom(struct Core *c, const float *w, const ULONG *ix);
void  Core31_VbEnd(struct Core *c);
ULONG Core31_VbArray(struct Core *c, ULONG cap, ULONG on);
ULONG Core31_VbArrayOn(struct Core *c, ULONG cap);
void  Core31_VbWeightsOf(struct Core *c, ULONG size, const float *in, float *out);

#endif /* CORE_CORE31_H */
