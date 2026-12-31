/*
 * core.h -- RadeonGL's GL core: GL state in GL terms, matrices, immediate
 * mode, client arrays, texture objects, and their R200 encoding.
 *
 * Pure C89 without OS calls (decision D2.1): memory, VRAM and the GPU
 * fence come in through struct CoreEnv, the command stream is an R2Cs
 * (src/r200). So the same code runs in the library and in the host tests,
 * which check every packet it emits with the packet checker.
 *
 * How the parts meet (concept 6.5, docs/d2-review.md):
 *  - GL calls change the state in struct Core and set dirty bits; nothing
 *    is emitted then.
 *  - glBegin (and every array draw) first emits the dirty state as R200
 *    register blocks (hwstate.c), then opens one 3D_DRAW_IMMD_2 packet.
 *  - Every glVertex writes its packed vertex straight into that packet:
 *    xyz floats, one colour dword, a texture coordinate pair per enabled
 *    unit. glEnd closes the packet.
 *  - Textures live in VRAM (vram.c), written a dword at a time in the
 *    GPU's byte order.
 *
 * Byte order of what the core writes into VRAM: every dword is the value
 * the 68k stores, the "68k view" the whole packet layer uses (r2cs.h).
 * Texels are packed so the little-endian GPU reads them right: two 16-bit
 * texels t0, t1 go out as SWAP16(t0) << 16 | SWAP16(t1).
 */

#ifndef CORE_CORE_H
#define CORE_CORE_H

#include <exec/types.h>
#include "glconst.h"
#include "glextra.h"
#include "gl13.h"
#include "r2cs.h"
#include "r2emit.h"

/* Limits */
#define CORE_UNITS        6       /* texture units: the R200's six (GL 1.3 phase 1, 2026-11-12) */
/* Units the narrow ways handle -- the hot vertex and array paths, which
 * write a vertex's texture coordinates for units 0 and 1 only. A draw that
 * may need more (c->wide_on: a unit above 1 enabled, or a cube map, whose
 * coordinates have three components) goes tex13.c's way instead, so
 * GLQuake's two-unit paths keep their code. */
#define CORE_NARROW       2
#define CORE_MAX_TEX      4096    /* texture names 0..4095 */
#define CORE_TEX_OWN      129     /* ... the last of them the library's own (rgl31.c: glDrawPixels, glBitmap) */
#define CORE_MAX_LEVELS   12      /* 2048 x 2048 down to 1 x 1 */
#define CORE_MAX_TEXSIZE  2048
#define CORE_MV_DEPTH     32
#define CORE_P_DEPTH      8
#define CORE_T_DEPTH      8
#define CORE_IMMD_VERTS   256     /* vertices reserved per glBegin; more are split */
#define CORE_STATE_MAX    1024    /* dwords the whole state takes at most (MEASURED 182 unlit,
                                   * about 560 with eight lights: test_state_max) */
#define CORE_LIGHTS       8       /* GL_LIGHT0..7, the R200's TCL lights */
#define CORE_DRAW_DW      64      /* an array draw's packets after the state */
#define CORE_STREAM_BYTES (512UL * 1024)  /* VRAM for locked arrays and indices, refilled every frame */
#define CORE_UCACHE_BYTES (4096UL * 1024)  /* VRAM keeping uploads across frames (array.c) */
#define CORE_UCACHE_MIN   (1024UL * 1024)  /* the smallest cache: at the start and for textures (halved down to it) */
/* 4 MB since 2026-11-14 (the user): Reflector's Billiards model keeps ~2.3 MB
 * of static arrays, and in 2 MB it missed almost every block in every frame
 * (290 hits, 1090 misses). A heap or fast RAM without room for 4 MB gets 2,
 * then 1 (Core_Init, Core_SetVram). */
/* 2 MB since 2026-11-06: GLQuake's static world (GL_RGL_static_arrays) takes
 * 663 KB, 775 KB with its T-junction points kept; with the models and indices
 * of a frame that overflowed 1 MB, and what did not fit went through the
 * stream every frame (MEASURED A4000D: +10 KB a frame, -6% at 320 x 240). */
#define CORE_UQ           4096            /* cache entries at the start, oldest first */
#define CORE_UQ_BYTES     1024            /* the cache has one entry per KB: 4096 at 4 MB */
#define CORE_UQ_MAX       32768           /* uslot holds an entry's index + 1 in a UWORD */
/* 2026-11-14 (docs/concept-dynamic-upload-cache.md, the user): the cache
 * starts at CORE_UCACHE_BYTES and grows when it keeps missing blocks it had
 * to drop (ucgrow.c): the entries, their lookup table and the mirror grow
 * with it, CORE_UQ / CORE_USLOTS are only the start's sizes. */
/* 4096 since 2026-11-14: with the 4 MB cache GLQuake's ~1425 blocks fit by
 * their bytes, and 1024 entries ran out first -- every allocation then
 * failed against this frame's entries, and demo1 lost 8.75% (ab_u4m: 9243
 * misses against 2134). Allocated beside struct Core (core.c), not in it. */
#define CORE_UDIRTY       32              /* staged: ranges for the back end to copy */
#define CORE_USLOTS       16384           /* their lookup table (a power of two): a key
                                           * looks in 4 slots from its own (array.c
                                           * UPROBE); with all 4 taken an insert takes
                                           * the stalest, so a small table loses live
                                           * entries (MEASURED 2026-11-03, one slot a
                                           * key: 256 slots cost misses; at 4096 a new
                                           * hash function cost 22% more misses by which
                                           * entries happened to collide) */

/* One upload the cache holds: its key (two hashes of the packed dwords and
 * their count, a kind folded into the second) and where it is. */
struct CoreUEntry
{
    ULONG h1, h2, ndw;
    ULONG pos;              /* offset in the cache region */
    ULONG bytes;
    ULONG epoch;            /* last drawn in: never evicted within it */
    ULONG slot;
    ULONG ref;              /* hit since the ring last passed it (second chance) */
};

/* What the core needs from its host (the library or a test). */
struct CoreEnv
{
    APTR (*alloc)(APTR env, ULONG size);            /* zeroed, or NULL */
    void (*free)(APTR env, APTR mem, ULONG size);
    /* As alloc, but the bytes are left as they are: only for a buffer
     * whose every reader reads only what was written into it first (the
     * upload cache's mirror, Core_SetVram; 2026-11-12, the fast create:
     * clearing 2 MB cost ~90 ms). Freed with free. NULL: alloc is used. */
    APTR (*alloc_raw)(APTR env, ULONG size);
    /* Return once the GPU has finished everything emitted so far. Needed
     * before the CPU rewrites VRAM the GPU may still read. */
    LONG (*wait_idle)(APTR env);
    APTR env;
};

/* The render target: colour and depth buffers in VRAM. */
struct CoreTarget
{
    ULONG width, height;
    ULONG color_gpu;
    ULONG color_pitch;      /* pixels, a multiple of 8 */
    ULONG color_format;     /* R_COLOR_FORMAT_RGB565 or _ARGB8888 */
    ULONG depth_gpu;        /* Z16 */
    ULONG depth_pitch;      /* pixels, a multiple of 8 */
};

/* A block of VRAM the core suballocates (textures, arrays): vram.c, and
 * ucgrow.c, which moves the upload cache's own block's start. */
struct CoreHeapBlock
{
    struct CoreHeapBlock *next;     /* by address */
    ULONG offset;
    ULONG size;
};

struct CoreHeap
{
    ULONG gpu;              /* GPU address of the first byte */
    ULONG *cpu;             /* CPU address of the same byte */
    ULONG size;             /* bytes */
    ULONG used;             /* bytes handed out */
    ULONG peak;             /* the most ever handed out at once */
    ULONG fails;            /* allocations refused (no gap large enough) */
    struct CoreHeapBlock *blocks;   /* allocated blocks, by address */
};

/* A texture object. */
struct CoreTex
{
    ULONG name;
    ULONG w, h;             /* level 0 */
    ULONG lw, lh;           /* log2 of w and h when both are powers of two */
    ULONG pot;              /* both powers of two */
    ULONG levels;           /* level_mask bit n: level n holds texels */
    ULONG base;             /* GL base format: GL_RGB, GL_RGBA, GL_LUMINANCE ... */
    ULONG hwfmt;            /* R_TXFORMAT_* (| R_TXFORMAT_ALPHA_IN_MAP) */
    ULONG cpp;              /* bytes per texel in VRAM */
    ULONG gpu;              /* VRAM of level 0, 0 = none */
    ULONG bytes;            /* allocated */
    ULONG lofs[CORE_MAX_LEVELS];    /* byte offset of each level */
    ULONG pitch[CORE_MAX_LEVELS];   /* bytes per row of each level */
    ULONG min_filter, mag_filter, wrap_s, wrap_t;
    ULONG use_epoch;        /* the epoch it was last drawn in (0: never) */
    ULONG view;             /* R4: a back end's bitmap view (texview.c), its handle; 0 none */
    /* GL 1.3 phase 1 (tex13.c), all 0 for a texture without them */
    ULONG x13;              /* stored and uploaded by tex13.c (a cube map, ARGB1555) */
    ULONG xparm;            /* a phase-1 parameter set: Tex13_TexRegs adjusts the registers */
    ULONG cube;             /* a cube map: six faces, face_bytes apart */
    ULONG face_bytes;
    ULONG face_lv[6];       /* each face's levels (levels: those all six have) */
    ULONG wrap_x;           /* GL_MIRRORED_REPEAT / GL_CLAMP_TO_BORDER: TXFILTER clamp bits */
    ULONG aniso;            /* GL_TEXTURE_MAX_ANISOTROPY_EXT, 0 or 1: none */
    ULONG base_level;       /* GL_TEXTURE_BASE_LEVEL */
    ULONG max_level_set, max_level;     /* GL_TEXTURE_MAX_LEVEL */
    LONG min_lod, max_lod;  /* GL_TEXTURE_MIN/MAX_LOD, whole levels; lod_set: given */
    ULONG lod_set;
    ULONG border;           /* GL_TEXTURE_BORDER_COLOR as PP_BORDER_COLOR: A R G B bytes */
    /* anisotropy in the fast route (2026-11-25): TXFILTER's anisotropic bit
     * of the min field and its MAX_ANISO ratio, ORed in by both validate
     * copies (hwvalid.h); 0: none. Set by tex13.c with the parameter. */
    ULONG aniso_hw;
    /* minigl 31 M6 (core31.c, 2026-12-12): a 3D texture, its slices stored
     * one above the other as a 2D texture of w x (h * depth) -- the R200's
     * own layout of level 0 -- and GL_TEXTURE_WRAP_R (0: GL_REPEAT) */
    ULONG vol;              /* bound to GL_TEXTURE_3D: a 3D texture from then on */
    ULONG vol_ld;           /* log2 of its depth */
    ULONG wrap_r;
    /* 2026-12-24 (texlost.c): the levels whose texels went with the texture
     * heap and were not loaded again, a cube map's per face */
    UWORD lost[6];
};

/* R4 (texview.c): the formats a back end's bitmap view may have */
#define CORE_VIEW_RGB565    1
#define CORE_VIEW_ARGB1555  2
#define CORE_VIEW_ARGB8888  3

/* Client vertex arrays (glVertexPointer ...). */
struct CoreArray
{
    ULONG enabled;
    ULONG size;             /* components */
    ULONG type;             /* GL_FLOAT, GL_UNSIGNED_BYTE ... */
    ULONG stride;           /* bytes, 0 = tight */
    const UBYTE *ptr;
};

/* Dirty bits: which R200 register blocks must be emitted before the next draw. */
#define D_INIT      0x00000001UL    /* R2E_TclDefaults + R2E_RasterDefaults */
#define D_TARGET    0x00000002UL    /* colour + depth target */
#define D_VIEWPORT  0x00000004UL
#define D_SCISSOR   0x00000008UL
#define D_RB3D      0x00000010UL    /* RB3D_CNTL */
#define D_ZSTENCIL  0x00000020UL
#define D_BLEND     0x00000040UL
#define D_ALPHA     0x00000080UL    /* PP_MISC */
#define D_PPCNTL    0x00000100UL
#define D_SECNTL    0x00000200UL    /* SE_CNTL + UCP_VERT_BLEND_CTL (cull) */
#define D_PLANEMASK 0x00000400UL
#define D_TEX0      0x04000000UL    /* unit n: D_TEX0 << n, bits 26..31 (six units since GL 1.3
                                     * phase 1: contiguous, so that DIRTY_UNIT stays a shift --
                                     * 0.11 had units 0 and 1 at bits 11 and 12, now free) */
#define D_COMBINE   0x00002000UL
#define D_MATRIX    0x00004000UL    /* MVP upload */
#define D_VTXFMT    0x00008000UL
#define D_ZBIAS     0x00010000UL
#define D_POINTSIZE 0x00020000UL
#define D_VAP       0x00040000UL    /* SE_VAP_CNTL + SE_VTE_CNTL: back to TCL after a clear */
#define D_LIGHT     0x00080000UL    /* TCL lighting: controls, lights, materials (light.c) */
#define D_TEXGEN    0x00100000UL    /* TCL texgen and texture matrices (texgen.c) */
#define D_FOG       0x00200000UL    /* fog colour and coefficients, line width (fog.c) */
#define D_ALL       0xfc3fffffUL    /* (bits 11, 12, 23..25 unused) */
#define D_TFACTOR   0x00400000UL    /* a GL_TEXTURE_ENV_COLOR alone (texfinal.c); not in D_ALL: D_COMBINE
                                     * sends the colours of the units it runs for itself */

/* Enables (struct Core.enables) */
#define EN_ALPHA_TEST   0x0001UL
#define EN_BLEND        0x0002UL
#define EN_CULL_FACE    0x0004UL
#define EN_DEPTH_TEST   0x0008UL
#define EN_DITHER       0x0010UL
#define EN_FOG          0x0020UL
#define EN_SCISSOR      0x0040UL
#define EN_POLY_OFFSET  0x0080UL    /* GL_POLYGON_OFFSET_FILL */
#define EN_ZOFFSET      0x0100UL    /* MGL_Z_OFFSET */
#define EN_LIGHTING     0x0200UL
/* accepted and stored, no R200 effect (yet): */
#define EN_STENCIL      0x0400UL    /* no stencil buffer: a no-op, but a valid cap */
#define EN_PERSPECTIVE  0x0800UL    /* MGL_PERSPECTIVE_MAPPING: the R200 always is */
#define EN_NORMALIZE    0x1000UL
#define EN_COLOR_MATERIAL 0x2000UL
#define EN_LINE_STIPPLE 0x4000UL
#define EN_POLY_STIPPLE 0x8000UL
#define EN_LOGIC_OP     0x10000UL
#define EN_TEXGEN_S     0x20000UL
#define EN_TEXGEN_T     0x40000UL
#define EN_SMOOTH       0x80000UL   /* point, line, polygon smoothing */
#define EN_LIGHT0       0x100000UL  /* lights 0..7: bits 20..27 */

/* struct Core.blend_since, the R200 hang's waits (compat.c): which pixels
 * may still be in flight since the engine was last idle */
#define HANG_BLENDED    0x0001UL    /* blended: a unit switch and every unit 1+ block wait */
#define HANG_ALPHA      0x0002UL    /* alpha-tested: a unit switch waits (2026-12-06) */

/* A light, as GL keeps it: position and spot direction in eye
 * coordinates (glLightfv transforms them by the modelview of its call). */
struct CoreLight
{
    float ambient[4], diffuse[4], specular[4];
    float pos[4];
    float dir[3];
    float spot_exp, spot_cut;
    float att[3];           /* constant, linear, quadratic */
};

/* A material (front and back). */
struct CoreMaterial
{
    float emission[4], ambient[4], diffuse[4], specular[4];
    float shininess;
};

/* --- r200shaders: vertex programs (vprog.c, src/r200/r2pvs.h) ------------- */
#include "r2afs.h"                  /* struct R2AfsImage: the fragment shader's registers */
struct CoreFShader;                 /* fshader.c */
#define VP_MAX_INST   64            /* v1: the second instruction bank */
#define VP_MAX_PARAM  96            /* v1: the second parameter bank */
/* 2026-12-27, large programs (vplarge.c): more of either, over both banks */
#define VPL_MAX_INST  128
#define VPL_MAX_PARAM 192
#define VP_FOG_ROW    0x5d          /* the row on the fixed function's fog vector (fog.c), or on its copy */

struct CoreVProgL                   /* a large program: where its code and tables are */
{
    ULONG size;                     /* this allocation's bytes: the struct, then what is large */
    ULONG inst0;                    /* its first instruction's slot: 0, or 64 for small code */
    ULONG row0;                     /* its first parameter's row: 0, or 96 for small parameters */
    ULONG *instr;                   /* VPL_MAX_INST x 4 behind the struct, or the object's own */
    ULONG *bind;                    /* VPL_MAX_PARAM x 2, likewise */
    float (*konst)[4];              /* VPL_MAX_PARAM, likewise */
};

struct CoreVProg                    /* a program object (lib/rglprog.c owns it) */
{
    ULONG ninstr, nparams, pos_end, nbind, nconst;
    ULONG inputs, outputs;          /* RVP_IN_*, RVP_OUT_* */
    ULONG serial;                   /* new at every load: what the card holds is known by it */
    ULONG loaded;                   /* a program was loaded into it */
    ULONG local_ver;                /* new at every program.local change */
    ULONG length;                   /* the blob's bytes (GL_PROGRAM_LENGTH_ARB) */
    ULONG texm_mask;                /* bit u: a binding reads texture matrix u */
    ULONG ntemps;                   /* temporaries it uses */
    ULONG tex_reach[6];             /* the outputs texcoord input n reaches (RVP_OUT_*) */
    ULONG instr[VP_MAX_INST * 4];   /* the PVS dwords, parameters moved up a bank */
    ULONG bind[VP_MAX_PARAM * 2];   /* RVP bindings */
    float konst[VP_MAX_PARAM][4];
    float local[VP_MAX_PARAM][4];   /* program.local[n] */
    ULONG nlive;                    /* the first nlive bindings are no constants */
    ULONG naddr;                    /* 1: it uses the address register (ARL) */
    ULONG ps2_serial;               /* the load whose point size sprite.c has seen to */
    /* 2026-12-27, vplarge.c */
    struct CoreVProgL *lg;          /* NULL: a small program */
    float (*local2)[4];             /* program.local[96..191], NULL: never set, all 0 */
    ULONG ps2_add;                  /* sprite.c's own last instruction in that load: its number + 1, 0 none */
};

struct CoreVPState                  /* per context: Core.vp */
{
    struct CoreVProg *prog;         /* bound to GL_VERTEX_PROGRAM_ARB, or NULL */
    ULONG enabled;                  /* glEnable(GL_VERTEX_PROGRAM_ARB) */
    ULONG active;                   /* enabled, bound and loaded: the hooks send it */
    ULONG env_ver;
    float env[VP_MAX_PARAM][4];     /* program.env[n] */
    /* what the card holds, lost at a rebase (sent_gen != rebase_gen) */
    ULONG sent_gen, sent_serial, sent_vap;
    ULONG p_serial, p_local, p_env, p_mv, p_proj;
    ULONG room;                     /* what VProg_Prepare asks for ahead of the draw: VP_ROOM, VPL_ROOM */
    ULONG p_unused[5];              /* (with room the p_tex[6] of 2026-12-03: every place stays) */
    ULONG stat_uploads, stat_param_uploads;
    ULONG pbuf[VP_MAX_PARAM * 4];   /* the parameters as sent */
    float mvp[16];
    /* ATI_fragment_shader (2026-12-03, vprog.c; the shader itself:
     * src/core/fshader.c, owned by lib/rglprog.c) */
    const struct CoreFShader *fs_src;   /* bound, or NULL */
    ULONG fs_enabled;               /* glEnable(GL_FRAGMENT_SHADER_ATI) */
    ULONG fs_active;                /* enabled, bound and ended: the hooks send it */
    ULONG fs_src_ver;               /* new at every redefinition of the bound shader */
    ULONG fs_cmp_ver;               /* the version the image was compiled from */
    ULONG fs_mask;                  /* the textured units it was compiled for */
    ULONG fs_serial;                /* new at every compile */
    ULONG fs_sent_serial, fs_sent_gen;
    ULONG fs_quiet;                 /* a clear or present runs: the shader stays off (VProg_Quiet) */
    float fs_global[8][4];          /* glSetFragmentShaderConstantATI outside a shader */
    struct R2AfsImage fs_img;       /* the compiled registers */
    /* 2026-12-03, the audit's fixes (docs/audit-2026-12-03-r200shaders.md) */
    ULONG fs_cube;                  /* the cube units it was compiled for */
    ULONG rare_emit;                /* the state block VProg_Rare sent the image in */
    ULONG out1_sent;                /* SE_TCL_OUTPUT_VTX_FMT_1 as FsFormat sent it, 0: the core's */
    ULONG out1_lost;                /* ... since overwritten by the core's */
    ULONG b0_used;                  /* a program sat on bank 0: the dirty bits its end asks for
                                     * (RadeonGLVProgBank0=1: D_INIT; one that wrote VP_FOG_ROW,
                                     * in either bank since 2026-12-27: D_FOG) */
    ULONG p_texm[6][16];            /* the texture matrices' bits as sent (texm_mask) */
    ULONG stat_param_vecs;          /* parameter vectors sent */
    /* 2026-12-27, vplarge.c */
    struct CoreVPStateL *lg;        /* NULL until a large program is loaded */
    float (*env2)[4];               /* program.env[96..191], NULL: never set, all 0 */
};
/* the state twice, then the program and the shader at most: VAP, code and its
 * controls, parameters, the image, RE_CNTL, the output format and the waits */
#define VP_SEND_MAX   1024
#define VP_ROOM       (2 * CORE_STATE_MAX + VP_SEND_MAX)
#define VPL_SEND_MAX  1536          /* a large program: 1,308 of it, a shader's image 129 */
#define VPL_ROOM      (2 * CORE_STATE_MAX + VPL_SEND_MAX)

struct CoreMat
{
    float m[16];            /* column-major, as GL keeps it */
    ULONG ver;              /* new at every change; a push copies it, a pop
                             * brings the saved one back */
};

struct Core
{
    struct R2Cs *cs;
    struct CoreEnv env;
    struct CoreTarget target;
    struct CoreHeap heap;
    ULONG dirty;
    ULONG error;            /* first error since glGetError, GL_NO_ERROR = 0 */
    ULONG tex_swap;         /* texel dwords stored byte-reversed (no aperture swap) */
    ULONG epoch;            /* GPU-idle epoch: bumped whenever the GPU is known idle */
    ULONG rebase_gen;       /* counts Core_Forget: the GPU's state, or what was emitted, is gone */

    /* enables and state, in GL terms */
    ULONG enables;
    ULONG tex_enabled[CORE_UNITS];  /* glEnable(GL_TEXTURE_2D) on that unit */
    ULONG blend_src, blend_dst;
    ULONG alpha_func;
    float alpha_ref;
    ULONG depth_func;
    ULONG depth_mask;
    float depth_near, depth_far;
    ULONG cull_mode;        /* GL_FRONT, GL_BACK, GL_FRONT_AND_BACK */
    ULONG front_face;       /* GL_CCW or GL_CW */
    ULONG shade_model;
    ULONG color_mask;       /* bit 0 r, 1 g, 2 b, 3 a */
    float clear_color[4];
    float clear_depth;
    LONG  vp_x, vp_y, vp_w, vp_h;
    LONG  sc_x, sc_y, sc_w, sc_h;
    float poly_factor, poly_units;
    float zoffset;          /* mglSetZOffset: direct depth delta */
    float point_size;
    ULONG polygon_mode;
    ULONG lock_mode;
    ULONG sync;
    float min_tri_area;

    /* texture units */
    ULONG active_unit;      /* glActiveTextureARB */
    ULONG client_unit;      /* glClientActiveTextureARB */
    ULONG bound[CORE_UNITS];        /* texture name per unit */
    ULONG tex_env[CORE_UNITS];      /* GL_MODULATE, GL_REPLACE ... */
    struct CoreTex **tex;           /* CORE_MAX_TEX entries */

    /* matrices */
    ULONG matrix_mode;
    struct CoreMat mv[CORE_MV_DEPTH];
    struct CoreMat proj[CORE_P_DEPTH];
    struct CoreMat texm[CORE_UNITS][CORE_T_DEPTH];
    ULONG mv_top, proj_top, tex_top[CORE_UNITS];

    /* current vertex attributes */
    float cur_st[CORE_UNITS][2];
    ULONG cur_color;        /* packed as the GPU reads it: a << 24 | b << 16 | g << 8 | r */
    float cur_colorf[4];
    ULONG colorf_set;       /* cur_colorf came from glColor4f as given (vertex.c) */
    float cur_normal[3];

    /* the open immediate packet (glBegin .. glEnd) */
    ULONG prim;             /* GL mode, or CORE_NO_PRIM */
    ULONG hwprim;           /* R_VF_PRIM_* */
    ULONG units_on;         /* bit n: the vertex carries texture set n */
    ULONG vfast;            /* glVertex may write straight into the packet (vtxfast.h) */
    ULONG vnorm;            /* lighting on: vertices carry a normal (light.c; Core_Enable
                             * keeps it). Lit vertices never take the unlit hot path:
                             * vlimit is vbase for them, so every glVertex lands in
                             * Emit's slow branch (MEASURED 2026-11-07: checks on the
                             * shared path cost GLQuake ~1%) */
    /* GL 1.3 phase 1 (tex13.c, 2026-11-12): where the hot paths turn off
     * to it. Here, near the top, so that their tests stay short. */
    ULONG vslow;            /* vertices take Emit's slow branch: vnorm or wide_on */
    ULONG wide_on;          /* a unit above 1 enabled, or a cube map: vertices and array
                             * draws go tex13.c's way (core.h CORE_NARROW) */
    ULONG x_route;          /* glEnable(GL_TEXTURE_2D) and the texture calls go to tex13.c:
                             * the active unit above 1, or a cube map enabled anywhere */
    ULONG cube_on;          /* bit u: GL_TEXTURE_CUBE_MAP enabled on unit u */
    ULONG comb_x;           /* bit u: unit u's environment is tex13.c's (GL_COMBINE);
                             * COMB_X_Z24 (below) no unit's */
    ULONG tex_x;            /* the texture registers need tex13.c's touch (Tex13_TexRegs):
                             * a texture with phase-1 parameters, or a unit's LOD bias;
                             * TEX_X_PROJ (below) a unit that divides by q */
    /* What lighting, fog, texgen and wide lines add to registers the hot
     * paths build, worked out when that state changes (light.c
     * Core_Extras), so the hot paths OR them in without a test */
    ULONG x_vdw;            /* dwords a vertex grows by: 3 with a normal */
    ULONG x_fmt0;           /* SE_VTX_FMT_0: the normal */
    ULONG x_out0;           /* SE_TCL_OUTPUT_VTX_FMT_0: the specular colour (fog) */
    ULONG x_compsel;        /* COMP_SEL: lit colour, fog colour, computed texture coordinates */
    ULONG x_pp;             /* PP_CNTL: FOG_ENABLE, ANTI_ALIAS_LINE (extras.c) */
    ULONG x_ucp;            /* UCP_VERT_BLEND_CTL: the TCL's fog mode */
    ULONG x_se;             /* SE_CNTL: WIDELINE_ENABLE */
    ULONG x_eye;            /* the TCL needs the modelview (lighting, fog, eye texgen) */
    ULONG vtx_dw;           /* dwords a vertex */
    ULONG *vbase;           /* first vertex of the open packet */
    ULONG *vptr;            /* where the next vertex goes */
    ULONG *vlimit;          /* end of the reserved room (one spare vertex for loops) */
    ULONG nverts;           /* vertices in the open packet */
    ULONG first[10];        /* the primitive's first vertex (fans, polygons, loops) */
    ULONG split_parity;     /* triangle strips: the carried part starts odd */

    /* the vertex format last emitted */
    ULONG hw_fmt0, hw_fmt1, hw_units;

    /* Registers as last emitted, so a block is sent only when a value
     * differs (a bind usually changes TXOFFSET and TXFORMAT alone). ~0 is
     * never a real value: Hw_Forget sets it wherever the GPU's state is
     * lost (init, present, clear, a dropped frame). */
    ULONG hw_tex[CORE_UNITS][7];    /* TXFILTER..TXPITCH, TXMULTI_CTL, TXOFFSET */
    ULONG hw_comb[CORE_UNITS][4];   /* TXCBLEND, TXCBLEND2, TXABLEND, TXABLEND2 */
    ULONG hw_ppcntl;
    ULONG blend_since;              /* pixels the unit wait guards may be in flight since the engine was
                                     * last idle: HANG_BLENDED, HANG_ALPHA (compat.c Compat_HangWait) */
    ULONG mat_ver;          /* the last matrix version handed out */
    ULONG hw_mv_ver;        /* the modelview and projection versions whose */
    ULONG hw_proj_ver;      /* product is in the TCL's MVP now (~0: none) */

    /* client arrays */
    struct CoreArray va, ca, ta[CORE_UNITS];
    LONG  lock_first, lock_count;   /* glLockArraysEXT, count 0 = none */

    /* the stream block: VRAM the locked arrays and their indices are
     * written to, from 0 again once the GPU is idle */
    ULONG stream_off;       /* heap offset */
    ULONG stream_size;      /* 0: no stream (arrays go the immediate way) */
    ULONG stream_pos;
    ULONG *stream_cpu;      /* where its dwords are written: the heap, or a
                             * back end's staging buffer (Core_SetVram) */
    ULONG stream_direct;    /* written into the heap itself, inside vram_begin/end */
    ULONG stream_gen;       /* counts Core_GpuIdle: the stream restarted at 0 */

    /* Video RAM a back end reaches only for a moment (a P96 bitmap that
     * moves when unlocked, docs/design-card-backend.md): texels are written
     * only between vram_begin, which returns where the heap is now (NULL:
     * out of reach, the upload is lost and counted), and vram_end. NULL
     * hooks: heap.cpu is always valid (the null card, the host tests). */
    ULONG *(*vram_begin)(APTR env);
    void (*vram_end)(APTR env);
    ULONG stat_vram_lost;
    ULONG lk_valid;         /* the locked range is in the stream */
    ULONG lk_gpu;           /* where */
    ULONG lk_units;         /* with these texture sets */
    ULONG no_fast;          /* tests: pack locked arrays the general way only */
    ULONG no_shadow;        /* tests: forget the shadow registers at every validate */
    ULONG lk_color;         /* and these current values (for disabled arrays) */
    float lk_st[CORE_UNITS][2];

    /* statistics for tests and the census */
    ULONG stat_prims, stat_verts, stat_splits, stat_state_emits, stat_idle_waits;
    ULONG stat_lock_uploads, stat_lock_draws, stat_stream_wraps;
    ULONG stat_unit_waits;          /* the R200 hang fix: WAIT_UNTILs before a texture-unit switch */

    /* The upload cache (array.c): locked ranges and index lists kept in
     * video RAM across frames. With a staged stream (ustaged) its new
     * entries go into a fast-RAM mirror of the region, and the back end
     * copies the dirty ranges at its flush, inside its one lock
     * (Core_UCacheCopied). */
    ULONG ucache_off, ucache_size, ucache_pos, ucache_on;
    ULONG ustaged;
    ULONG *ushadow;                 /* CORE_UCACHE_BYTES of fast RAM, staged only; 16-byte aligned */
    APTR ushadow_mem;               /* as env.alloc_raw (or alloc) gave it (16 bytes more), for env.free */
    ULONG udirty_off[CORE_UDIRTY], udirty_len[CORE_UDIRTY];  /* bytes in the region */
    ULONG udirty_n, udirty_all;
    struct CoreUEntry *uq;          /* uq_mask + 1 entries (ucgrow.c allocates them with the cache) */
    ULONG uq_head, uq_n;
    ULONG uq_mask;                  /* entries - 1 (a power of two) */
    ULONG ufull_epoch;              /* the epoch in which UAlloc found no room */
    UWORD *uslot;                   /* uslot_mask + 1 slots: uq index + 1, 0 = empty */
    ULONG uslot_mask;
    ULONG *ughost;                  /* uq_mask + 1 key pairs the cache dropped or refused (ucgrow.c) */
    ULONG no_ucache;                /* tests, RadeonGLUploadCache=0 */
    /* glHint(GL_RGL_STATIC_ARRAYS_HINT): GL_NICEST keys the world format
     * (positions + two texture units, no colour array) by the arrays'
     * addresses instead of their bytes -- the program promises they do not
     * change; GL_FASTEST forgets every such key (a new generation). */
    ULONG static_arrays, static_gen;
    /* glHint(GL_RGL_STATIC_INDICES_HINT): GL_NICEST keys 16-bit index lists
     * by address (and count, lock), unread; GL_DONT_CARE off; GL_FASTEST off
     * and every address key forgotten (the generation shared with arrays) */
    ULONG static_indices;
    ULONG static_tag;               /* glHint(GL_RGL_ARRAYS_TAG_HINT, tag): in the model
                                     * format's static key (a program that writes new
                                     * bytes at an address changes it) */
    /* 2026-11-06, glHint(GL_RGL_DYNAMIC_ARRAYS_HINT): GL_NICEST -- the
     * program says the next draws' vertices are new each time (an animated
     * model's interpolated frame): no key, no hashing, no place in the
     * upload cache, straight into the stream; GL_DONT_CARE or GL_FASTEST off */
    ULONG dynamic_arrays;
    ULONG stat_dyn_v;               /* vertex blocks streamed under that hint */
    ULONG stat_uc_hits, stat_uc_misses, stat_uc_saved, stat_uc_written;
    ULONG stat_uc_smiss_v, stat_uc_smiss_i;  /* misses while the static hints were on */
    ULONG stat_stream_bytes;    /* written into the stream (vertices + indices): bus bytes */

    /* Lighting (light.c, 2026-11-07): the TCL lights in eye space. At the
     * end of the struct, so that the hot fields above keep their places
     * (lighting is rare; GLQuake never lights). */
    struct CoreArray na;            /* glNormalPointer */
    ULONG *vlimit_lit;              /* a lit draw's real vlimit (vertex.c) */
    ULONG light_dirty;              /* bit n: light n; LD_MATERIAL, LD_MODEL */
    ULONG hw_light[6];              /* LIGHT_MODEL_CTL_0/1, PER_LIGHT_CTL_0..3 as last emitted */
    ULONG hw_mvl_ver;               /* modelview whose MV and inverse transpose the TCL has (~0: none) */
    ULONG lm_local;                 /* GL_LIGHT_MODEL_LOCAL_VIEWER */
    ULONG lm_twoside;               /* GL_LIGHT_MODEL_TWO_SIDE */
    ULONG cm_face, cm_mode;         /* glColorMaterial */
    float lm_ambient[4];            /* GL_LIGHT_MODEL_AMBIENT */
    struct CoreLight light[CORE_LIGHTS];
    struct CoreMaterial mtl[2];     /* front, back */
    ULONG lit_first[32];            /* first[] of a slow vertex (vslow: lit, or wide -- up to
                                     * 3 + 3 + 1 + 6 x 3 = 25 dwords) */

    /* Texture coordinate generation and texture matrices (texgen.c,
     * 2026-11-07): per unit, S and T */
    ULONG tg_on[CORE_UNITS];        /* S 1, T 2, R 4, Q 8: glEnable(GL_TEXTURE_GEN_S ..) */
    ULONG tg_mode[CORE_UNITS][2];   /* GL_OBJECT_LINEAR, GL_EYE_LINEAR, GL_SPHERE_MAP */
    float tg_obj[CORE_UNITS][2][4]; /* object planes */
    float tg_eye[CORE_UNITS][2][4]; /* eye planes, in eye coordinates */
    ULONG tg_sphere;                /* units with a sphere map (normals, local viewer) */
    ULONG tg_eyepos;                /* units that need the eye position (modelview in the TCL) */
    ULONG tcl_tex;                  /* units whose coordinates the TCL computes (COMP_SEL) */
    ULONG hw_tg[5];                 /* TEX_PROC_CTL_2, _3, _0, _1, CYL_WRAP as last emitted */
    ULONG hw_tm[CORE_UNITS][16];    /* each unit's TCL matrix as last uploaded: its rows, as bits
                                     * (tg_known: whether) */

    /* Fog and wide lines (fog.c, 2026-11-07) */
    ULONG fog_mode;                 /* GL_LINEAR, GL_EXP, GL_EXP2 */
    float fog_density, fog_start, fog_end;
    float fog_color[4];
    float line_width;
    ULONG wide_line;                /* line_width > 1: SE_CNTL's WIDELINE_ENABLE */
    ULONG fog_tcl;                  /* fog_mode as UCP_VERT_BLEND_CTL's bits */
    ULONG pack_align, unpack_align; /* glPixelStorei (lib/rglread.c) */
    ULONG hw_fog[3];                /* PP_FOG_COLOR (~0 without fog: fogfinal.c), the vector's c and
                                     * d as last emitted */
    ULONG hw_linew;                 /* SE_LINE_WIDTH as last emitted */

    /* minigl.library 29.1's other calls (compat.c, 2026-11-08): state they
     * keep. At the end too, for the same reason as lighting's. */
    ULONG pack_row, pack_skip_px, pack_skip_rows, pack_swap, pack_lsb;
    ULONG unpack_row, unpack_skip_px, unpack_skip_rows, unpack_swap, unpack_lsb;
    ULONG tg_look;                          /* units whose texture matrix or texgen changed since
                                             * Texgen_Update last ran (texproj.c) */
    ULONG tg_known;                         /* units whose matrix hw_tm is the card's */
    ULONG q_rows;                           /* units whose matrix in the TCL has a q row other than
                                             * 0 0 0 1 (texproj.c) */
    ULONG q_aside;                          /* ... whose coordinates a draw's point sprites make */
    ULONG fmt_more;                         /* not 0: Hw_VertexFormat asks Proj_Format, too */
    struct CoreTexgen *tg_more;             /* R's and Q's planes, once a program sets one (texproj.c) */
    /* Texture coordinates with a q (coord4.c, 2026-12-29) */
    ULONG q_in;                             /* units whose vertices carry four coordinates */
    ULONG q_ptr;                            /* ... whose glTexCoordPointer had four */
    ULONG cur_qx[CORE_UNITS];               /* the current q's bits ^ 1.0's: 0 is 1.0 */
    ULONG q_idle;                           /* draws in a row that needed none of them */
    ULONG q_ask;                            /* the table's slots: 0 not asked for, 1 they are in, 2 not */
    ULONG q_slots;                          /* what of them the library has in (lib/rglcoord4.c) */
    ULONG q_word;                           /* a q's bits, read back as a float */
    ULONG q_kept;                           /* unit 0's cur_qx during VProg_Aside */
    const struct CoreVProg *q_prog;         /* the program and the load of it that write a w for the */
    ULONG q_serial, q_outputs;              /* coordinates q_outputs (Coord4_Outputs) */
    ULONG q_gen;                            /* units whose planes are worked out at the vertex: */
    float *q_plane;                         /* 4 x 4 a unit, S T R Q on the object's x y z 1 */
                                            /* (24 longwords with q_rows' six: a copy of the colours that
                                             * nothing read, until 2026-12-28. Every place stays) */
    ULONG tf_color[CORE_UNITS];             /* GL_TEXTURE_ENV_COLOR, per unit, as PP_TFACTOR_n wants
                                             * it: A R G B bytes */
    ULONG draw_buffer, read_buffer;         /* glDrawBuffer, glReadBuffer */
    ULONG single_buffer;                    /* a window or bitmap context (the library sets it) */
    ULONG cur_edge;                         /* glEdgeFlag */
    float cur_index;                        /* glIndex */
    struct CoreArray ea, ia;                /* edge flag and colour index arrays: stored only */
    ULONG poly_offset_line, poly_offset_point;  /* GL_POLYGON_OFFSET_LINE/POINT: stored */
    ULONG array_xform;                      /* MGL_ARRAY_TRANSFORMATIONS: stored, as 29.1 does */
    ULONG unpack_plain;                     /* the unpack state texture.c reads (compat.c) */
    ULONG blend_eq_rgb, blend_eq_a;         /* glBlendEquation (GL_FUNC_ADD ...) */
    ULONG blend_src_a, blend_dst_a;         /* glBlendFuncSeparate's alpha factors ... */
    ULONG blend_sep;                        /* ... when they differ from colour's */
    ULONG blend_x;                          /* either of the above: hwstate.c lets compat.c emit */
    ULONG shared_pal;                       /* GL_SHARED_TEXTURE_PALETTE_EXT: stored, as 29.1 */
    ULONG pal_size, pal_base;               /* glColorTable: entries (0 = none yet), base format */
    UBYTE *pal;                             /* ... 256 x R, G, B, A, allocated at the first call */

    /* glPolygonMode (polymode.c, 2026-11-11): polygons as edges or points,
     * culled on the CPU. At the end too, for the same reason. */
    ULONG pm_front, pm_back;                /* GL_FILL, GL_LINE or GL_POINT */
    ULONG pm_mask;                          /* bit m: GL mode m is not drawn filled (0: all are) */
    ULONG pm_on;                            /* the open glBegin collects into pm_cs */
    ULONG pm_prim;                          /* ... its GL mode */
    ULONG pm_seq;                           /* ... its packets drawn so far */
    ULONG pm_nev;                           /* glEdgeFlag changes in pm_cs */
    ULONG pm_flag0;                         /* the edge flag at pm_cs's first vertex */
    struct R2Cs *pm_real;                   /* the stream cs was before */
    struct R2Cs pm_cs;                      /* the collecting stream */
    struct PmWork *pm;                      /* its buffers, allocated at the first glPolygonMode */
    /* 2026-11-14, R4 (GL_RGL_bitmap_view, texview.c): a back end's board
     * bitmap as a texture. open checks the view (a struct the back end
     * knows: lib/rglview.h) for w x h texels, rgba: the alpha byte counts;
     * gives its first texel's GPU address, the row pitch in bytes, the
     * format (CORE_VIEW_*) and a handle; 0 = taken, else refused. close
     * gives the handle back. NULL: no views (GL_INVALID_OPERATION). */
    LONG (*view_open)(APTR env, const void *view, ULONG w, ULONG h, ULONG rgba,
                      ULONG *gpu, ULONG *pitch, ULONG *fmt, ULONG *handle);
    void (*view_close)(APTR env, ULONG handle);
    ULONG views;                    /* textures that are views now */
    /* 2026-11-14, the upload cache grows and shrinks (ucgrow.c,
     * docs/concept-dynamic-upload-cache.md) */
    ULONG ucache_region;            /* the heap block's bytes (>= ucache_size: a refused mirror) */
    ULONG ucache_start;             /* the size it started with (the log; the floor until 2026-11-21) */
    ULONG ucache_max;               /* the largest it reached */
    ULONG ucache_fixed;             /* RadeonGLUploadCache=n: this size, no growing */
    ULONG ug_again;                 /* bytes sent again lately (capacity misses; leaks away) */
    ULONG ug_calm;                  /* frames left before a grow may be tried */
    ULONG ug_wrote;                 /* stat_uc_written at the last miss */
    ULONG ug_ghost;                 /* the last miss was a capacity miss: UG_KEPT, UG_REFUSED */
    ULONG ug_why;                   /* the last grow refused: UG_HEAP, UG_FASTRAM */
    ULONG stat_uc_cap;              /* capacity misses: keys the cache had dropped or refused */
    ULONG stat_uc_grows, stat_uc_shrinks, stat_uc_refused;

    /* GL 1.3 phase 1 (tex13.c, 2026-11-12): units 2..5, cube maps, the
     * combiner, sampling. At the end, for the same reason as the rest. */
    ULONG en_2d;                            /* bit u: GL_TEXTURE_2D enabled (tex_enabled[u] is
                                             * the unit's effective enable: 2D or cube) */
    /* The bindings by target. bound[u] is the texture drawn: the cube
     * map's while cube_on has u. Kept by tex13.c once x_route is set
     * (before, bound[u] is the 2D binding and bound_2d may lag it). */
    ULONG bound_2d[CORE_UNITS];
    ULONG bound_cube[CORE_UNITS];
    float cur_r[CORE_UNITS];                /* the current r of each unit (cube maps) */
    float lod_bias[CORE_UNITS];             /* GL_TEXTURE_LOD_BIAS_EXT per unit */
    struct CoreComb
    {
        ULONG rgb, a;                       /* GL_COMBINE_RGB, GL_COMBINE_ALPHA */
        ULONG src_rgb[3], src_a[3];         /* GL_SOURCEn_RGB/ALPHA */
        ULONG op_rgb[3], op_a[3];           /* GL_OPERANDn_RGB/ALPHA */
        ULONG scale_rgb, scale_a;           /* log2 of GL_RGB_SCALE / GL_ALPHA_SCALE: 0, 1, 2 */
    } comb[CORE_UNITS];
    ULONG hw_txx[CORE_UNITS][7];            /* BORDER_COLOR, CUBIC_FACES, CUBIC_OFFSET_F1..F5 */
    ULONG hw_tfs[CORE_UNITS];               /* PP_TFACTOR_n as last sent; ~tf_color[n]: not known, or
                                             * not sent yet (texfinal.c) */
    ULONG unpack_done;                      /* compat.c laid the rows out: GL's default unpack */
    ULONG spec_sep;                         /* GL_SEPARATE_SPECULAR_COLOR */
    ULONG rescale;                          /* GL_RESCALE_NORMAL */
    ULONG tg_r_mode[CORE_UNITS];            /* glTexGen(GL_R): GL_REFLECTION_MAP ... */
    ULONG hw_stq_d3d;                       /* RE_CNTL's STQn_D3D bits as last sent (cube maps) */
    ULONG hang_units;                       /* Compat_HangWait: the texture units at its last call */
    /* V30's little-endian arrays (MGL_ARRAY_TRANSFORMATIONS off, tex13.c):
     * one vertex's elements, byte-swapped -- the vertex, colour and normal
     * arrays, then the texture units' (4 components of up to 8 bytes) */
    ULONG le_buf[3 + CORE_UNITS][8];
    /* 2026-11-29, glDrawArrays on locked arrays (arrayrun.c): the run's
     * 16-bit indices, kept for the next draw; freed by Compat_Free */
    UWORD *da_ix;
    ULONG da_ix_n;                          /* entries allocated */
    /* 2026-11-29, display lists into arrays (lib/rgldlist.c): while set,
     * the GLU quadrics hand their vertices here instead of drawing them
     * (compat.c) */
    struct CoreQSink *qsink;
    /* 2026-12-03, r200shaders (vprog.c): the vertex-program state, NULL
     * until the context's first program call. LAST, so no field before it
     * moves (GLQuake's hot fields keep their offsets). */
    struct CoreVPState *vp;
    /* 2026-12-12, minigl 31 M6 (tex13.c, core31.c): GL_TEXTURE_3D. After vp,
     * so no field before it moves; 32 bytes, so struct Rgl's fields after
     * the core keep their place in the 68060's 16-byte lines. */
    ULONG vol_on;                           /* bit u: GL_TEXTURE_3D enabled on unit u */
    ULONG bound_3d[CORE_UNITS];             /* the 3D bindings (tex13.c, as bound_cube) */
    ULONG tex_loss;                         /* texlost.c: texture heaps lost, times 2; + 1: gone just now */
    /* 2026-12-27, fogfinal.c: the words the card's fog values were computed
     * from, so that a switch of the fog computes none of them again. All 0 as
     * a context begins; 64 bytes, for struct Rgl's lines as above. */
    struct CoreFogLast
    {
        ULONG raw[7];                       /* fog_mode .. fog_color[2] as they lie there */
        ULONG raw_width;                    /* line_width: linew */
        ULONG rgb;                          /* fog_color packed */
        ULONG linew;                        /* SE_LINE_WIDTH */
        ULONG vec;                          /* cd are raw's (computed with the fog on only) */
        ULONG cd[2];                        /* the vector's c and d */
        ULONG func, ref;                    /* alpha_func, alpha_ref: misc */
        ULONG misc;                         /* PP_MISC */
    } fog_last;
    /* 2026-12-29, the upload cache grows when it is needed (ucgrow.c). All 0
     * as a context begins; 32 bytes, for struct Rgl's lines as above. */
    ULONG ug_sent;                          /* stat_stream_bytes at the last miss */
    ULONG ug_gen;                           /* static_gen at the last frame's end */
    ULONG ug_pin;                           /* the epoch in which every entry was marked as drawn */
    ULONG ug_busy;                          /* the epoch in which heap memory was freed that the GPU
                                             * may still write (a depth buffer: core31.c, rgl31.c) */
    ULONG stat_uc_again;                    /* bytes the capacity misses sent */
    ULONG ug_rest[3];
};

struct PmWork;

/* The primitive's first vertex, wherever its size puts it (vertex.c) */
#define CORE_FIRST(c) ((c)->vslow ? (c)->lit_first : (c)->first)

#define CORE_NO_PRIM 0xffffffffUL

/* --- Life cycle (core.c) ------------------------------------------------------ */

/* Initialise c for the stream cs, the target t and the texture heap
 * [heap_gpu, heap_gpu + heap_size) mapped at heap_cpu. Returns 0 or a GL
 * error (GL_OUT_OF_MEMORY). Nothing is emitted until the first draw.
 * c must be all zero bits on entry: from a zeroing allocator (MEMF_CLEAR,
 * calloc), static storage, or cleared whole by the caller after Core_Free
 * of the same struct. Core_Init does not clear it again (2026-11-12, the
 * fast create; the library's struct Rgl comes MEMF_CLEAR). Host builds
 * check every byte and stop the run if one is not zero. */
ULONG Core_Init(struct Core *c, struct R2Cs *cs, const struct CoreEnv *env,
                const struct CoreTarget *t, ULONG heap_gpu, ULONG *heap_cpu,
                ULONG heap_size);
void  Core_Free(struct Core *c);
ULONG Core_GetError(struct Core *c);
void  Core_Error(struct Core *c, ULONG err);

/* Emit every dirty register block (before a draw; tests call it too). */
LONG  Core_Validate(struct Core *c);
/* r200shaders (vprog.c) */
extern ULONG VProg_Bank0;                                   /* RadeonGLVProgBank0=1 */
LONG  VProg_Load(struct CoreVProg *p, const UBYTE *blob, ULONG len, const char **why);
struct CoreVPState *VProg_State(struct Core *c);           /* made at the first call */
void  VProg_Free(struct Core *c);
void  VProg_Bind(struct Core *c, struct CoreVProg *p);
void  VProg_Enable(struct Core *c, ULONG on);
void  VProg_Env(struct Core *c, ULONG i, const float *v);
void  VProg_Local(struct CoreVProg *p, ULONG i, const float *v);
void  VProg_SendParams(struct Core *c, struct CoreVPState *s, const struct CoreVProg *p); /* vpparam.c */
/* vplarge.c: programs over 64 instructions or 96 parameters. The library loads
 * every program through VProgL_Load; it and the setters (any index, _Local for
 * the bound object) answer GL's error or 0; after an error nothing has changed. */
ULONG VProgL_Load(struct Core *c, struct CoreVProg *p, const UBYTE *blob, ULONG len, const char **why);
struct CoreVProg *VProgL_NewProg(struct Core *c);               /* an object, nothing loaded; or NULL */
void  VProgL_FreeProg(struct Core *c, struct CoreVProg *p);     /* ... with its large parts; NULL: nothing */
struct CoreVPState *VProgL_NewState(struct Core *c);            /* VProg_State's */
void  VProgL_FreeState(struct Core *c);                         /* VProg_Free's */
ULONG VProgL_Env(struct Core *c, ULONG i, const float *v);
ULONG VProgL_Local(struct Core *c, ULONG i, const float *v);
LONG  VProgL_Send(struct Core *c, struct CoreVPState *s);       /* vprog.c Send's */
ULONG VProg_Active(struct Core *c);                        /* a vertex program or a fragment shader runs */
ULONG VProg_Enabled(struct Core *c);                       /* ... is enabled (runs, or its draws are refused) */
void  VProg_FsBind(struct Core *c, const struct CoreFShader *f);  /* NULL: none */
void  VProg_FsEnable(struct Core *c, ULONG on);
void  VProg_FsChanged(struct Core *c);                     /* the bound shader was redefined */
void  VProg_Quiet(struct Core *c, ULONG on);               /* around a clear or present (lib/rgltable.c) */
ULONG VProg_Aside(struct Core *c);                         /* both off for a draw of the library's own, unit 0's
                                                            * generated Q, too (texproj.c) */
void  VProg_AsideEnd(struct Core *c, ULONG was);           /* ... and on again, was Aside's answer */
ULONG VProg_AsideBase(struct Core *c);                     /* the two alone (vpaside.c) */
void  VProg_AsideEndBase(struct Core *c, ULONG was);
ULONG VProg_Prepare(struct Core *c);                       /* before a draw; nonzero: refused, skip it */
ULONG VProg_Rare(struct Core *c, ULONG d);                 /* Hw_Rare's end (light.c) */
void  VProg_Extras(struct Core *c);                        /* Core_Extras' end (extras.c) */

/* Room for the whole state and ndw dwords of draw packets, made BEFORE a
 * draw validates or computes an address: a flush -- and a frame the back
 * end drops, which asks for the whole state again (Core_Rebase) -- happens
 * here, never between the state and its draw. A macro: every draw passes
 * here (MEASURED: a call per draw cost GLQuake ~0.4 ms a frame). */
#define CORE_ROOM(c, ndw) ((void) R2_ROOM((c)->cs, CORE_STATE_MAX + (ndw)))

/* glScissor's box is empty while the scissor test is on: draws and clears
 * touch nothing (the R200's box cannot be empty: hwstate.c). */
ULONG Core_ScissorEmpty(struct Core *c);
#define CORE_SCISSOR_EMPTY(c) (((c)->enables & EN_SCISSOR) && Core_ScissorEmpty(c))

/* The host knows the GPU has finished everything emitted so far (a frame's
 * fence passed): every texture may be rewritten without waiting. */
void  Core_GpuIdle(struct Core *c);

/* A back end whose video RAM is reached only inside a lock: the hooks of
 * struct Core's vram_begin/vram_end (env as CoreEnv's), and a fast-RAM
 * staging buffer of CORE_STREAM_BYTES for the locked-array stream, which
 * the back end copies to the stream's place in the heap before the GPU
 * runs. staging NULL: the stream is written into the heap itself, one
 * vram_begin/vram_end around each locked draw's vertices and indices (the
 * GPU must be idle between the back end's flushes). MEASURED on the
 * A4000D: a staged dword is written to fast RAM, read back and written
 * across the bus, and fast RAM there streams at 13-16 MB/s; a lock pair
 * costs 18 us. */
void  Core_SetVram(struct Core *c, ULONG *(*begin)(APTR env), void (*end)(APTR env),
                   ULONG *staging);

/* A staged back end copied the upload cache's dirty ranges (udirty_*, or
 * all of ushadow when udirty_all) to the region in the heap: clear them. */
void  Core_UCacheCopied(struct Core *c);

/* The upload cache's size (ucgrow.c, 2026-11-14). Core_UCacheFrame: the end
 * of a frame, the GPU idle (Core_GpuIdle just called): the cache may grow.
 * Core_UCacheTop: its block to the heap's end, where it can grow in place;
 * before the first draw and the first texture, after Core_SetVram.
 * Core_UCacheFix: RadeonGLUploadCache=n, n MB and no growing; then too.
 * Core_UCacheShrink: a texture found no room; the cache gives half of itself
 * back, down to CORE_UCACHE_MIN, then all of it (waits for the GPU): TRUE if
 * it did, so the texture may try again. Core_TexAlloc: Heap_Alloc, trying
 * again like that. */
void  Core_UCacheFrame(struct Core *c);
void  Core_UCacheFix(struct Core *c, ULONG bytes);
void  Core_UCacheTop(struct Core *c);
ULONG Core_UCacheShrink(struct Core *c);
ULONG Core_TexAlloc(struct Core *c, ULONG bytes, ULONG align);

/* The heap or the render target moved (P96 moved an unlocked bitmap): every
 * texture's GPU address follows the heap, the target takes its new
 * addresses, and the whole state is emitted again. What was emitted before
 * holds the old addresses: the back end drops it. */
void  Core_Rebase(struct Core *c, ULONG heap_gpu, ULONG color_gpu, ULONG depth_gpu);
/* 2026-11-06: a new render target for a resized context (mglResizeContext):
 * size, pitches, format and addresses; the state is emitted again. The heap
 * and what it holds stay. */
void  Core_Retarget(struct Core *c, const struct CoreTarget *t);

/* The GPU's state is gone (a reset of its 3D blocks), or what was emitted
 * never reached it (a dropped frame: Core_Rebase calls it): the whole state
 * is emitted again, and a draw being built sends it ahead of itself. */
void  Core_Forget(struct Core *c);

/* --- State (state.c) ------------------------------------------------------------ */

void Core_Enable(struct Core *c, ULONG cap, ULONG on);
ULONG Core_IsEnabled(struct Core *c, ULONG cap);
void Core_BlendFunc(struct Core *c, ULONG src, ULONG dst);
void Core_AlphaFunc(struct Core *c, ULONG func, float ref);
void Core_DepthFunc(struct Core *c, ULONG func);
void Core_DepthMask(struct Core *c, ULONG flag);
void Core_DepthRange(struct Core *c, double n, double f);
void Core_CullFace(struct Core *c, ULONG mode);
void Core_FrontFace(struct Core *c, ULONG mode);
void Core_ShadeModel(struct Core *c, ULONG mode);
void Core_ColorMask(struct Core *c, ULONG r, ULONG g, ULONG b, ULONG a);
void Core_Viewport(struct Core *c, LONG x, LONG y, LONG w, LONG h);
void Core_Scissor(struct Core *c, LONG x, LONG y, LONG w, LONG h);
void Core_PolygonOffset(struct Core *c, float factor, float units);
void Core_PolygonMode(struct Core *c, ULONG face, ULONG mode);
void Core_PointSize(struct Core *c, float size);
void Core_ClearColor(struct Core *c, float r, float g, float b, float a);
void Core_ClearDepth(struct Core *c, double d);
void Core_Hint(struct Core *c, ULONG target, ULONG mode);
void Core_SetZOffset(struct Core *c, float offset);
void Core_ActiveTexture(struct Core *c, ULONG unit);
void Core_ClientActiveTexture(struct Core *c, ULONG unit);
void Core_TexEnvi(struct Core *c, ULONG target, ULONG pname, LONG param);

/* --- Matrices (matrix.c) ------------------------------------------------------- */

void Core_MatrixMode(struct Core *c, ULONG mode);
void Core_LoadIdentity(struct Core *c);
void Core_LoadMatrixf(struct Core *c, const float *m);
void Core_MultMatrixf(struct Core *c, const float *m);
void Core_PushMatrix(struct Core *c);
void Core_PopMatrix(struct Core *c);
void Core_Translatef(struct Core *c, float x, float y, float z);
void Core_Scalef(struct Core *c, float x, float y, float z);
void Core_Rotatef(struct Core *c, float angle, float x, float y, float z);
void Core_RotateAxis(struct Core *c, float s, float co, LONG axis);   /* glRotatefEXTs */
void Core_RotateAxisDeg(struct Core *c, float angle, LONG axis);     /* glRotatefEXT */
void Core_Ortho(struct Core *c, double l, double r, double b, double t, double n, double f);
void Core_Frustum(struct Core *c, double l, double r, double b, double t, double n, double f);
struct CoreMat *Core_TopMatrix(struct Core *c, ULONG mode);
void Mat_Mul(float *out, const float *a, const float *b);    /* out = a x b, column-major */
float Core_Sin(float deg);    /* degrees, float, no libm */
float Core_Cos(float deg);
float Core_Sqrt(float v);      /* FSQRT where there is one, 0 for v <= 0 */

/* --- Immediate mode (vertex.c) ------------------------------------------------- */

void Core_Begin(struct Core *c, ULONG mode);
void Core_End(struct Core *c);
void Core_Vertex3f(struct Core *c, float x, float y, float z);
void Core_Vertex4f(struct Core *c, float x, float y, float z, float w);
void Core_TexCoord2f(struct Core *c, float s, float t);
void Core_MultiTexCoord2f(struct Core *c, ULONG unit, float s, float t);

/* The hot path as IEEE single bit patterns (r2cs.h R2_FBITS): a vertex
 * that never passes through an FPU register. On the A4000D's 060 every
 * FPU instruction the old path spent on moving floats around (load, store
 * back for the next call) cost more than the integer work. */
void Core_VertexBits(struct Core *c, ULONG x, ULONG y, ULONG z);
#define CORE_TEXCOORD_BITS(c, u, s, t) \
    (((ULONG *) (void *) (c)->cur_st[u])[0] = (s), ((ULONG *) (void *) (c)->cur_st[u])[1] = (t))
void Core_Color4ub(struct Core *c, ULONG r, ULONG g, ULONG b, ULONG a);
void Core_Color4f(struct Core *c, float r, float g, float b, float a);
void Core_Normal3f(struct Core *c, float x, float y, float z);
/* Called whenever a state the library's specialised hooks follow changes
 * (lib/rgltable.c): c->vnorm (the vertices carry a normal: lighting,
 * sphere maps; texgen.c) or c->pm_mask (polygons not filled; polymode.c).
 * One function for every context. */
typedef void (*CoreStateHook)(struct Core *c);
void Core_SetStateHook(CoreStateHook fn);

/* --- Client arrays (array.c) ---------------------------------------------------- */

void Core_EnableClientState(struct Core *c, ULONG array, ULONG on);
void Core_VertexPointer(struct Core *c, LONG size, ULONG type, LONG stride, const void *p);
void Core_ColorPointer(struct Core *c, LONG size, ULONG type, LONG stride, const void *p);
void Core_TexCoordPointer(struct Core *c, LONG size, ULONG type, LONG stride, const void *p);
void Core_NormalPointer(struct Core *c, ULONG type, LONG stride, const void *p);     /* coord4.c */
void Core_LockArrays(struct Core *c, LONG first, LONG count);
void Core_UnlockArrays(struct Core *c);
void Core_DrawArrays(struct Core *c, ULONG mode, LONG first, LONG count);
void Core_DrawElements(struct Core *c, ULONG mode, LONG count, ULONG type, const void *idx);

/* --- Lighting (light.c) --------------------------------------------------------- */

/* GL 1.1 lighting, drawn by the R200's TCL in eye space (Mesa's r200
 * driver: r200_state.c). n: how many values v holds (1 for the f calls). */
void Core_Lightfv(struct Core *c, ULONG light, ULONG pname, const float *v, ULONG n);
void Core_LightModelfv(struct Core *c, ULONG pname, const float *v, ULONG n);
void Core_Materialfv(struct Core *c, ULONG face, ULONG pname, const float *v, ULONG n);
void Core_ColorMaterial(struct Core *c, ULONG face, ULONG mode);
void Core_GetLightfv(struct Core *c, ULONG light, ULONG pname, float *v);
void Core_GetMaterialfv(struct Core *c, ULONG face, ULONG pname, float *v);

/* --- Fog and wide lines (fog.c) -------------------------------------------------- */

void Core_Fogfv(struct Core *c, ULONG pname, const float *v, ULONG n);
void Core_LineWidth(struct Core *c, float w);

/* --- Texture coordinate generation (texproj.c) ---------------------------------- */

void Core_TexGenfv(struct Core *c, ULONG coord, ULONG pname, const float *v, ULONG n);
void Core_TexGeni(struct Core *c, ULONG coord, ULONG pname, ULONG param);
void Core_TexGenEnable(struct Core *c, ULONG cap, ULONG on);     /* GL_TEXTURE_GEN_S .. Q, active unit */
ULONG Core_TexGenEnabled(struct Core *c, ULONG cap);

/* --- Textures (texture.c) ------------------------------------------------------- */

void Core_BindTexture(struct Core *c, ULONG target, ULONG name);
void Core_GenTextures(struct Core *c, LONG n, ULONG *names);
ULONG Core_IsTexture(struct Core *c, ULONG name);
void Core_DeleteTextures(struct Core *c, LONG n, const ULONG *names);
void Core_TexParameteri(struct Core *c, ULONG target, ULONG pname, LONG param);
void Core_TexImage2D(struct Core *c, ULONG target, LONG level, LONG internal,
                     LONG w, LONG h, LONG border, ULONG format, ULONG type,
                     const void *pixels);
void Core_TexSubImage2D(struct Core *c, ULONG target, LONG level, LONG x, LONG y,
                        LONG w, LONG h, ULONG format, ULONG type, const void *pixels);
struct CoreTex *Core_Texture(struct Core *c, ULONG unit);   /* bound and complete, or NULL */
/* R4 (texview.c): a view's bitmap found at another address by the back end
 * (at a flush): every texture of that view takes it */
void Core_TexViewMoved(struct Core *c, ULONG handle, ULONG gpu);

/* --- Frame (frame.c) --------------------------------------------------------------- */

void Core_Clear(struct Core *c, ULONG mask);
/* Set by the back end while another context's commands ran since one's last
 * flush: glClear asks it before it emits anything (lib/cardflip.c) */
typedef void (*CoreGoneHook)(struct Core *c);
extern CoreGoneHook core_gone_hook;
/* A target 2048 rows high (clrfinal.c, r2emit.h R2E_COORD_MAX): the
 * viewport squeezed below the R200's 2048 rows; Core_CoordFit squeezes the
 * y scale and offset (s[0], s[1]) for a target of fb rows */
void Core_ViewportFit(struct Core *c);
void Core_CoordFit(float *s, ULONG fb);

/* The screen a frame is presented to: a P96 bitmap's VRAM. */
struct CoreScreen
{
    ULONG gpu;              /* GPU address of the bitmap's first pixel (16-byte aligned) */
    ULONG pitch;            /* pixels, a multiple of 8 */
    ULONG format;           /* R_COLOR_FORMAT_RGB565 or _ARGB8888 */
    ULONG width, height;
};

/* Copy the target's colour buffer 1:1 to (x, y) on the screen with the 3D
 * engine (concept 6.7; Mesa r200_blit): flush the colour cache, wait for
 * the 3D engine, draw the back buffer as a texture into the screen. The
 * client's state comes back at the next draw. With c->sync, in bands from
 * the top down (frame.c): ahead of the beam all the way. */
void Core_Present(struct Core *c, const struct CoreScreen *s, LONG x, LONG y);       /* ssaa.c */
void Core_PresentBase(struct Core *c, const struct CoreScreen *s, LONG x, LONG y);   /* frame.c */

/* The synced present's bands (frame.c, 2026-11-12): a band at row a is
 * BAND0 + a / GROW rows high (480 rows: 27 bands; 720: 32; 1080: 38; 2048:
 * 48), at most BANDS of them. The copy stays ahead of the beam if it copies
 * more than 1 + 1 / GROW rows while the beam shows one and starts BAND0
 * rows' worth of copy time before the beam reaches row 0. CORE_PRESENT_DW:
 * the present's dwords at most after its Core_Validate -- 58 of state, 14 a
 * band (the back end's reserve holds it, lib/card.c). */
#define CORE_PRESENT_BAND0  8
#define CORE_PRESENT_GROW   16
#define CORE_PRESENT_BANDS  48
#define CORE_PRESENT_DW     (58 + 14 * CORE_PRESENT_BANDS)

/* --- Queries (get.c) --------------------------------------------------------------- */

void Core_GetFloatv(struct Core *c, ULONG pname, float *out);
ULONG Core_GetCount(ULONG pname);    /* values a glGet of pname returns */
void Core_GetIntegerv(struct Core *c, ULONG pname, LONG *out);
const char *Core_GetString(struct Core *c, ULONG name);

/* --- minigl.library 29.1's other calls (compat.c) ------------------------------------
 * Enables and client arrays reach compat.c through the plain calls' paths
 * for unknown values; glGet, glGetDoublev and texture uploads through the
 * ...X wrappers, which the library's hooks call instead (rare in GLQuake).
 * Code-layout and cache notes in compat.c. */

void Compat_Defaults(struct Core *c);
void Compat_Enable(struct Core *c, ULONG cap, ULONG on);           /* state.c's unknown caps */
ULONG Compat_IsEnabled(struct Core *c, ULONG cap);
void  Core_LineSmooth(struct Core *c, ULONG on);      /* glEnable(GL_LINE_SMOOTH) (extras.c) */
void Compat_ClientState(struct Core *c, ULONG array, ULONG on);    /* array.c's unknown arrays */
void Core_GetFloatvX(struct Core *c, ULONG pname, float *out);
void Core_GetIntegervX(struct Core *c, ULONG pname, LONG *out);
ULONG Core_GetCountX(ULONG pname);
void Core_GetPointerv(struct Core *c, ULONG pname, void **out);
void Core_PixelStore(struct Core *c, ULONG pname, LONG param);
void Core_TexImage2DX(struct Core *c, ULONG target, LONG level, LONG internal,
                      LONG w, LONG h, LONG border, ULONG format, ULONG type,
                      const void *pixels);
void Core_TexSubImage2DX(struct Core *c, ULONG target, LONG level, LONG x, LONG y,
                         LONG w, LONG h, ULONG format, ULONG type, const void *pixels);
void Core_TexEnvfv(struct Core *c, ULONG target, ULONG pname, const float *v);
void Core_CombExtra(struct Core *c, ULONG s, ULONG *cb, ULONG *ab);   /* hwstate.c */
void Core_ArrayElement(struct Core *c, LONG i);
void Core_MultiDrawArrays(struct Core *c, ULONG mode, const LONG *first, const LONG *count,
                          LONG primcount);
void Core_TexCoord4f(struct Core *c, float s, float t, float r, float q);           /* coord4.c: */
void Core_MultiTexCoord4f(struct Core *c, ULONG unit, float s, float t, float r, float q);
void Coord4_Current(struct Core *c, float *v);  /* GL_CURRENT_TEXTURE_COORDS, r and q as they are */
void Core_Perspective(struct Core *c, float fovy, float aspect, float zn, float zf);
void Core_LookAt(struct Core *c, const float *eye, const float *centre, const float *up);
void Core_DrawBuffer(struct Core *c, ULONG mode);
void Core_ReadBuffer(struct Core *c, ULONG mode);
void Core_EdgeFlag(struct Core *c, ULONG flag);
void Core_EdgeFlagPointer(struct Core *c, LONG stride, const void *p);
void Core_Index(struct Core *c, float index);
void Core_IndexPointer(struct Core *c, ULONG type, LONG stride, const void *p);
ULONG Core_AreTexturesResident(struct Core *c, LONG n, const ULONG *names);
void Core_PrioritizeTextures(struct Core *c, LONG n, const ULONG *names);
void Core_TexMemStat(struct Core *c, LONG *current, LONG *peak);
void Core_InterleavedArrays(struct Core *c, ULONG format, LONG stride, const void *p);
/* GL_EXTENSIONS (get.c); the library appends RGL_PALETTE_EXTENSIONS. MiniGLV3D's
 * spelling, so clients take the same paths (GLQuake finds GL_ARB_multitexture
 * inside GL_MGL_...). The standalone GL_ARB_multitexture comes FIRST: Doom 64
 * EX/EX+'s FindExtension restarts its strstr at the same spot after a hit
 * inside another word, so with GL_MGL_ARB_multitexture first it hangs at GL
 * init (a host simulation: standalone first OK, after it still a hang).
 * GL_EXT_texture_env_add: GL_ADD is implemented (hwstate.c) and accepted. */
#define CORE_EXTENSIONS "GL_ARB_multitexture GL_MGL_ARB_multitexture GL_EXT_compiled_vertex_array " \
                        "GL_MGL_packed_pixels GL_EXT_texture_env_add " \
                        "GL_RGL_static_arrays GL_RGL_dynamic_arrays GL_RGL_arrays_tag GL_RGL_resize_error " \
                        "GL_RGL_bitmap_view"
/* GL 1.3 phase 1 (tex13.c): features passed as values to calls MiniGL has.
 * The library appends it (lib/rglcompat.c): with it the string is longer
 * than C90's 509 characters, which the core's compilers must take. */
#define CORE_EXTENSIONS_13 " GL_ARB_texture_env_add " \
                        "GL_ARB_texture_env_combine GL_EXT_texture_env_combine GL_ARB_texture_env_dot3 " \
                        "GL_EXT_texture_env_dot3 GL_ARB_texture_env_crossbar GL_ATI_texture_env_combine3 " \
                        "GL_ARB_texture_border_clamp GL_ARB_texture_mirrored_repeat " \
                        "GL_EXT_texture_filter_anisotropic GL_SGIS_texture_edge_clamp GL_EXT_texture_edge_clamp " \
                        "GL_SGIS_texture_lod GL_EXT_texture_lod_bias GL_ARB_texture_cube_map " \
                        "GL_EXT_texture_cube_map GL_EXT_bgra GL_EXT_packed_pixels " \
                        "GL_EXT_separate_specular_color GL_EXT_rescale_normal"
extern const char Core_Extensions[];            /* compat.c: CORE_EXTENSIONS, linked late */
extern const char Core_GetPad[];                /* get.c: keeps the hot code in place */
extern const char Core_InitPad[];               /* core.c: the same */
#define RGL_PALETTE_EXTENSIONS " GL_EXT_color_table GL_EXT_paletted_texture GL_EXT_shared_texture_palette"
void Core_ColorTable(struct Core *c, ULONG target, ULONG internal, LONG width, ULONG format,
                     ULONG type, const void *data);
void Core_BlendEquation(struct Core *c, ULONG mode);
void Core_BlendFuncSeparate(struct Core *c, ULONG sr, ULONG dr, ULONG sa, ULONG da);
void Compat_BlendFuncReset(struct Core *c);     /* state.c: glBlendFunc after a separate one */
void Compat_EmitBlend(struct Core *c);          /* hwstate.c: D_BLEND with blend_x */
void Compat_HangWait(struct Core *c);           /* hwstate.c Core_Validate: the R200 hang's waits */
void Compat_Free(struct Core *c);               /* Core_Free: what compat.c allocated, */
void Compat_FreeBase(struct Core *c);           /* ... and texproj.c, which calls this */

/* glPolygonMode (polymode.c). The library's hooks call the ...X calls in
 * place of the plain ones: with every polygon filled they pass the call on
 * at once; vertex.c and array.c know nothing of it. */
void Core_PolygonModeX(struct Core *c, ULONG face, ULONG mode);
void Core_BeginX(struct Core *c, ULONG mode);
void Core_EndX(struct Core *c);
void Core_DrawArraysX(struct Core *c, ULONG mode, LONG first, LONG count);
/* glDrawArrays (arrayrun.c, 2026-11-29): a run inside glLockArraysEXT goes to
 * the card as glDrawElements does, anything else to Core_DrawArrays */
void Core_DrawArraysRun(struct Core *c, ULONG mode, LONG first, LONG count);
void Core_DrawArraysRunFreeBase(struct Core *c);
/* autolock.c, 2026-12-27: glDrawArrays without a lock takes one for itself,
 * from core_auto_min vertices on (0: not asked yet, ~0: never). The library
 * sets core_auto_ask (lib/rgl31.c): the default in, the wanted minimum out,
 * 0 for never; asked at the first such draw after a context ended */
void Core_DrawArraysAuto(struct Core *c, ULONG mode, LONG first, LONG count);
extern ULONG core_auto_min;
extern ULONG (*core_auto_ask)(ULONG def);
void Core_DrawArraysRunFree(struct Core *c);    /* Compat_Free: a context's end */
/* ... and glDrawElements, its range read from the indices. Core_AutoElements
 * 1: the lock is taken (the rest of the context's in a); draw, then
 * Core_AutoDone. 0: draw as before. The switch as the other one's. */
struct CoreAuto
{
    LONG lock_first;
    ULONG static_arrays, static_indices, dynamic_arrays, no_ucache;
    ULONG last;                     /* the last index: the current colour comes from it */
    ULONG draws;                    /* stat_lock_draws before */
};
ULONG Core_AutoElements(struct Core *c, struct CoreAuto *a, ULONG mode, LONG count, ULONG type,
                        const void *idx);
void Core_AutoDone(struct Core *c, const struct CoreAuto *a);
extern ULONG core_autoix_fixed;
extern ULONG core_autoix_least;
extern ULONG (*core_autoix_ask)(ULONG def);
/* 2026-12-04, big locked draws in pieces (arraysplit.c,
 * docs/concept-locked-split-2026-12.md): a locked range the stream cannot
 * hold is drawn as pieces, each with the lock narrowed to its vertices, so
 * the fast path (DrawLocked, widelock.c) takes them. The caller keeps the
 * state (lib/rglsplit.c: in struct Rgl, so struct Core keeps its size). */
struct CoreSplit
{
    ULONG *buf;                     /* converted pieces' indices (fans, polygons, loops) */
    ULONG draws;                    /* draws that went in pieces */
    ULONG pieces;                   /* pieces drawn the fast way */
    ULONG slow;                     /* primitives too wide for a piece: vertex by vertex */
};
#define CORE_SPLIT_MAX_IDX 8192UL   /* a piece's indices at most (buf: as many ULONGs) */
#define CORE_SPLIT_VD_MAX  31UL     /* the widest vertex: Tex13_Dw, 6 units of 4 */
ULONG Core_SplitMin(struct Core *c);    /* the smallest lock that may not fit, never 0 */
void Core_DrawElementsSplit(struct Core *c, struct CoreSplit *s, ULONG mode, LONG count,
                            ULONG type, const void *idx);
void Core_DrawArraysSplit(struct Core *c, struct CoreSplit *s, ULONG mode, LONG first,
                          LONG count);
void Core_SplitFree(struct Core *c, struct CoreSplit *s);
void Core_DrawElementsX(struct Core *c, ULONG mode, LONG count, ULONG type, const void *idx);
void Pm_EdgeFlag(struct Core *c);               /* compat.c: glEdgeFlag inside such a glBegin */
void Pm_Free(struct Core *c);                   /* Compat_Free */
LONG Core_Build2DMipmaps(struct Core *c, ULONG target, LONG internal, LONG w, LONG h,
                         ULONG format, ULONG type, const void *data);   /* 0 or a GLU error */
LONG Core_Build2DMipmapsBase(struct Core *c, ULONG target, LONG internal, LONG w, LONG h,
                             ULONG format, ULONG type, const void *data);

/* A GLU quadric's settings (GLU's values: GLU_SMOOTH 100000 ...) */
#define GLU_SMOOTH_Q    100000UL
#define GLU_FLAT_Q      100001UL
#define GLU_NONE_Q      100002UL
#define GLU_POINT_Q     100010UL
#define GLU_LINE_Q      100011UL
#define GLU_FILL_Q      100012UL
#define GLU_SILHOUETTE_Q 100013UL
#define GLU_OUTSIDE_Q   100020UL
#define GLU_INSIDE_Q    100021UL
struct CoreQuadric
{
    ULONG normals, texture, style, orientation;
};
/* c->qsink: a quadric's primitives, each vertex with its normal and
 * texture coordinates (NULL where the quadric gives none) */
struct CoreQSink
{
    void (*begin)(struct CoreQSink *k, ULONG mode);
    void (*vertex)(struct CoreQSink *k, const float *n, const float *st, const float *v);
    void (*end)(struct CoreQSink *k);
};
void Core_Sphere(struct Core *c, const struct CoreQuadric *q, float radius, LONG slices, LONG stacks);
void Core_Cylinder(struct Core *c, const struct CoreQuadric *q, float base, float top, float height,
                   LONG slices, LONG stacks);
void Core_Disk(struct Core *c, const struct CoreQuadric *q, float inner, float outer, LONG slices,
               LONG loops);

/* --- GL 1.3 phase 1 (tex13.c, linked late) ----------------------------------------
 * Units 2..5, cube maps (three texture coordinates), the full combiner
 * (ARB_texture_env_combine, dot3, crossbar, ATI's combine3), BGRA and the
 * packed pixel types, ARGB1555, border clamp, mirrored repeat, anisotropy,
 * LOD control, separate specular colour, GL_RESCALE_NORMAL. The hot code
 * turns off to it where a value it does not know arrives (an error branch)
 * or where one of the routing fields above says so. */
void  Tex13_Update(struct Core *c);     /* wide_on, vslow, x_route, comb_x, tex_x from the state */
/* minigl 31 M4 (core31.c, 2026-12-13): a Z24S8 buffer is made. comb_x's bit
 * no unit has, so every validate takes the wide copy (hwvalid.h), whose
 * Core31_Validate24 points the target at the buffer and sends its depth
 * format and stencil: the narrow copy, GLQuake's, stays as it was. */
#define COMB_X_Z24 0x80000000UL
#define TEX_X_PROJ 2UL              /* tex_x: a unit has a q row (texproj.c) or a q (coord4.c) */
ULONG Core31_Validate24(struct Core *c, ULONG d);   /* the dirty bits left to the validate */
void  Core31_ProgPre(struct Core *c);   /* under a program: ahead of its validate (vprog.c) */
ULONG Tex13_UnitsOn(struct Core *c, ULONG on);      /* Core_UnitsOn's units 2.. (wide_on) */
/* coord4.c, down to Tex13_Emit: */
ULONG Tex13_Dw(struct Core *c, ULONG units);        /* a wide vertex's dwords */
ULONG Tex13_Fmt1(struct Core *c, ULONG units);      /* SE_VTX_FMT_1 for it */
void Tex13_ReCntl(struct Core *c, ULONG units);     /* RE_CNTL's STQn_D3D for the cube units */
void  Tex13_Emit(struct Core *c, ULONG *p, ULONG x, ULONG y, ULONG z);  /* one wide vertex */
void  Tex13_DrawArrays(struct Core *c, ULONG mode, LONG first, LONG count);   /* widelock.c */
void  Tex13_DrawElements(struct Core *c, ULONG mode, LONG count, ULONG type, const void *idx);
void  Tex13_DrawArraysEach(struct Core *c, ULONG mode, LONG first, LONG count);  /* coord4.c: */
void  Tex13_DrawElementsEach(struct Core *c, ULONG mode, LONG count, ULONG type, const void *idx);
void  Tex13_ArrayElement(struct Core *c, LONG i);
void  Tex13_Fetch(struct Core *c, ULONG i, float *pos);    /* vertex i of the arrays, every unit */
void  Tex13_Enable2D(struct Core *c, ULONG on);     /* glEnable(GL_TEXTURE_2D) while x_route */
ULONG Tex13_Enable(struct Core *c, ULONG cap, ULONG on);  /* its caps: TRUE when one */
ULONG Tex13_IsEnabled(struct Core *c, ULONG cap, ULONG *on);
void  Tex13_BindTexture(struct Core *c, ULONG target, ULONG name);
void  Tex13_TexParameter(struct Core *c, ULONG target, ULONG pname, LONG param);
void  Tex13_TexImage2D(struct Core *c, ULONG target, LONG level, LONG internal, LONG w, LONG h,
                       LONG border, ULONG format, ULONG type, const void *pixels);
void  Tex13_TexSubImage2D(struct Core *c, ULONG target, LONG level, LONG x, LONG y, LONG w,
                          LONG h, ULONG format, ULONG type, const void *pixels);
void  Core_TexEnvRare(struct Core *c, ULONG target, ULONG pname, LONG param);      /* texfinal.c */
void  Tex13_TexEnvi(struct Core *c, ULONG target, ULONG pname, LONG param);        /* sprite.c */
void  Tex13_TexEnvfv(struct Core *c, ULONG target, ULONG pname, const float *v);
void  Tex13_TexEnviBase(struct Core *c, ULONG target, ULONG pname, LONG param);    /* tex13.c */
void  Tex13_TexEnvfvBase(struct Core *c, ULONG target, ULONG pname, const float *v);
LONG  Tex13_Combiner(struct Core *c, ULONG units);  /* EmitCombiner's, units above 1 or comb_x */
ULONG Tex13_PpCntl(struct Core *c, ULONG v, ULONG units);   /* PP_CNTL's blend bits, the same */
void  Tex13_TexRegs(struct Core *c, ULONG u, struct CoreTex *t, struct R2Tex *r);  /* tex_x: texproj.c */
void  Tex13_TexRegsBase(struct Core *c, ULONG u, struct CoreTex *t, struct R2Tex *r);  /* ... tex13.c's part */
ULONG Tex13_Query(struct Core *c, ULONG pname, float *v);   /* its glGet names: values, or 0 */
void  Tex13_LightModel(struct Core *c, ULONG pname, float v);

/* --- Internals shared between the core's files ---------------------------------- */

ULONG Hw_DepthFunc(ULONG glfunc);   /* GL compare function -> R200 0..7, ~0 if invalid */
ULONG Hw_BlendFactor(ULONG glf);    /* GL blend factor -> R_BLEND_GL_*, 0 if invalid */
void  Hw_VertexFormat(struct Core *c, ULONG units);   /* emit when it differs */
void  Hw_Forget(struct Core *c);    /* the GPU's state is unknown: emit everything again */
ULONG Core_UnitsOn(struct Core *c); /* units that texture the next draw */

LONG  Heap_Init(struct CoreHeap *h, ULONG gpu, ULONG *cpu, ULONG size);
ULONG Heap_Alloc(struct Core *c, ULONG size, ULONG align);   /* byte offset, or ~0 */
void  Heap_Free(struct Core *c, ULONG offset);
void  Heap_FreeAll(struct Core *c);
ULONG Heap_Top(const struct Core *c);  /* end of the highest allocation, bytes */

#endif /* CORE_CORE_H */
