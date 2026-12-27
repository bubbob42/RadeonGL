/*
 * r2pvs.h -- the R200's programmable vertex stream (PVS): the instruction
 * encoding, its memory and control registers, and the format of a vertex
 * program compiled on the host (docs/concept-shaders-2026-11.md, branch
 * r200shaders, 2026-12-03).
 *
 * The CONTRACT between four parts that are written separately:
 *   tools/vpcompile.py        ARB_vertex_program text -> an RVP blob
 *   test/host/r200sim.c       runs PVS programs on the host (pixel tests)
 *   src/r200/r2check.c        lets program and parameter uploads through
 *   src/core + lib            sends a bound program, r200shaders.library
 * Change it only together with all four.
 *
 * The encoding macros and constants are Mesa's (src/mesa/drivers/dri/r200/
 * r200_vertprog.h, r200_reg.h, Mesa amber), under this licence:
 *
 *   Copyright (C) 2005 Aapo Tahkola.  All Rights Reserved.
 *   Permission is hereby granted, free of charge, to any person obtaining a
 *   copy of this software and associated documentation files (the
 *   "Software"), to deal in the Software without restriction, including
 *   without limitation the rights to use, copy, modify, merge, publish,
 *   distribute, sublicense, and/or sell copies of the Software, and to
 *   permit persons to whom the Software is furnished to do so, subject to
 *   the following conditions: The above copyright notice and this
 *   permission notice (including the next paragraph) shall be included in
 *   all copies or substantial portions of the Software.
 *   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 *   OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 *   MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 *   IN NO EVENT SHALL THE COPYRIGHT OWNER(S) AND/OR ITS SUPPLIERS BE LIABLE
 *   FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF
 *   CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH
 *   THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * Plain C89, no host types: included by the 68k library (GCC and SAS/C),
 * the host simulator and tests (the RVP blob is BIG-ENDIAN on every host:
 * read it with the RVP_GET* helpers, never by casting).
 */

#ifndef R2PVS_H
#define R2PVS_H

/* --- limits (Mesa r200_vertprog.h; fglrx's native limits) ------------------ */
#define R2PVS_MAX_INST      128     /* two banks of 64 */
#define R2PVS_MAX_PARAM     192     /* two banks of 96 four-component vectors */
/* what a small program may use: one bank of each (RadeonGL runs it in the
 * second; src/core/core.h VP_MAX_INST, VP_MAX_PARAM). A program over one of
 * these is a large one (src/core/vplarge.c, 2026-12-27; the blob is the
 * same), and RadeonGL before that refuses it. tools/vpcompile.py holds
 * programs to these unless told --large. */
#define RVP_V1_MAX_INST     64
#define RVP_V1_MAX_PARAM    96
#define R2PVS_MAX_TEMPS     12
#define R2PVS_MAX_ARRAYS    12

/* --- where they live: TCL vector memory (SE_TCL_VECTOR_INDX_REG addresses,
 *     one address = one four-dword vector). The SAME memory the fixed-
 *     function TCL keeps its matrices (0x080..) and lights (0x028..) in: a
 *     bound program overwrites them, unbinding must send them again. A bank's
 *     write to PROG0 or PARAM0 lands in PROG1 / PARAM1 as well, one to the
 *     second bank stays there (measured, src/core/vplarge.c). ------------- */
#define R2PVS_PROG0         0x080   /* instructions 0..63 */
#define R2PVS_PROG1         0x180   /* instructions 64..127 */
#define R2PVS_PARAM0        0x000   /* parameters 0..95 */
#define R2PVS_PARAM1        0x100   /* parameters 96..191 */
#define R2PVS_BANK_INST     64
#define R2PVS_BANK_PARAM    96

/* --- control registers --------------------------------------------------- */
#define R2PVS_SE_VAP_CNTL           0x2080
#define   R2PVS_VAP_PROG_VTX_SHADER_ENABLE  0x00000004UL
#define R2PVS_VAP_PVS_CNTL_1        0x22d0
#define   R2PVS_CNTL_1_PROGRAM_START_SHIFT  0     /* first instruction */
#define   R2PVS_CNTL_1_POS_END_SHIFT        10    /* instruction after which the position is final */
#define   R2PVS_CNTL_1_PROGRAM_END_SHIFT    20    /* last instruction (ninstr - 1) */
#define R2PVS_VAP_PVS_CNTL_2        0x22d4
#define   R2PVS_CNTL_2_PARAM_OFFSET_SHIFT   0
#define   R2PVS_CNTL_2_PARAM_COUNT_SHIFT    16

/* TCL output component select (SE_TCL_OUTPUT_VTX_COMP_SEL): with a program
 * bound ONLY this changes, from the program's outputs. The output vertex
 * FORMAT (SE_TCL_OUTPUT_VTX_FMT_0/1) must keep matching the rasteriser's
 * configuration: an interpolator used later that is not in it locks the
 * chip up (Mesa r200_tcl.c). */

/* --- the instruction: four dwords, op/dst, src0, src1, src2 ----------------- */

/* dword 0: operation (bits 0..7), destination class (bits 8..12), index
 * (bits 13..17), write mask (bits 20..23) */
#define R2PVS_OP_DOT        1       /* DP4 (DP3: a source with W selected as ZERO) */
#define R2PVS_OP_MUL        2
#define R2PVS_OP_ADD        3
#define R2PVS_OP_MAD        4
#define R2PVS_OP_DST        5
#define R2PVS_OP_FRC        6
#define R2PVS_OP_MAX        7
#define R2PVS_OP_MIN        8
#define R2PVS_OP_SGE        9
#define R2PVS_OP_SLT        10
#define R2PVS_OP_ARL        13
#define R2PVS_OP_EXP        65
#define R2PVS_OP_LOG        66
#define R2PVS_OP_EXP_E      67      /* base e: fog */
#define R2PVS_OP_LIT        68      /* needs Mesa's special source setup */
#define R2PVS_OP_POW        69      /* likewise */
#define R2PVS_OP_RCP        70
#define R2PVS_OP_RSQ        72
#define R2PVS_OP_EX2        75
#define R2PVS_OP_LG2        76
#define R2PVS_OP_MAD_2      128     /* MAD with three different temporaries */

#define R2PVS_OUT_CLASS_TMP         (0UL << 8)
#define R2PVS_OUT_CLASS_ADDR        (3UL << 8)
#define R2PVS_OUT_CLASS_POS         (4UL << 8)
#define R2PVS_OUT_CLASS_COLOR       (5UL << 8)  /* index 0, 1 */
#define R2PVS_OUT_CLASS_TEXC        (6UL << 8)  /* index 0..5 */
#define R2PVS_OUT_CLASS_FOGC        (7UL << 8)
#define R2PVS_OUT_CLASS_POINTSIZE   (8UL << 8)
#define R2PVS_OUT_CLASS_MASK        (31UL << 8)
#define R2PVS_OUT_INDEX_SHIFT       13
#define R2PVS_OUT_INDEX_MASK        (31UL << 13)
#define R2PVS_OUT_WRITE_X           (1UL << 20)
#define R2PVS_OUT_WRITE_Y           (1UL << 21)
#define R2PVS_OUT_WRITE_Z           (1UL << 22)
#define R2PVS_OUT_WRITE_W           (1UL << 23)
#define R2PVS_OUT_WRITE_ALL         (15UL << 20)

#define R2PVS_MAKE_OP(op, cls, index, writemask) \
    ((unsigned long) (op) | (unsigned long) (cls) | \
     ((unsigned long) (index) << R2PVS_OUT_INDEX_SHIFT) | (unsigned long) (writemask))

/* dwords 1..3: a source -- class (bits 0..4), index (bits 5..12), a
 * selector per component (3 bits at 13, 16, 19, 22), negate per component
 * (bits 25..28) */
#define R2PVS_IN_CLASS_TMP      0
#define R2PVS_IN_CLASS_ATTR     1       /* a vertex input, R2PVS_IN_* below */
#define R2PVS_IN_CLASS_PARAM    2
#define R2PVS_IN_CLASS_NONE     9
#define R2PVS_IN_CLASS_MASK     31UL
/* bit 4 (Mesa's RelAddr << 4): the parameter at index + A0.x, A0.x as the
 * last ARL set it (floor of its source; class PARAM only) */
#define R2PVS_IN_REL            0x10UL
#define R2PVS_IN_INDEX_SHIFT    5
#define R2PVS_IN_INDEX_MASK     (255UL << 5)
#define R2PVS_SEL_X             0
#define R2PVS_SEL_Y             1
#define R2PVS_SEL_Z             2
#define R2PVS_SEL_W             3
#define R2PVS_SEL_ZERO          4
#define R2PVS_SEL_ONE           5
#define R2PVS_SEL_MASK          7UL
#define R2PVS_IN_X_SHIFT        13
#define R2PVS_IN_Y_SHIFT        16
#define R2PVS_IN_Z_SHIFT        19
#define R2PVS_IN_W_SHIFT        22
#define R2PVS_IN_NEG_X          (1UL << 25)
#define R2PVS_IN_NEG_Y          (1UL << 26)
#define R2PVS_IN_NEG_Z          (1UL << 27)
#define R2PVS_IN_NEG_W          (1UL << 28)

/* negmask: bit 0 X .. bit 3 W */
#define R2PVS_MAKE_SRC(index, sx, sy, sz, sw, cls, negmask) \
    (((unsigned long) (index) << R2PVS_IN_INDEX_SHIFT) | \
     ((unsigned long) (sx) << R2PVS_IN_X_SHIFT) | ((unsigned long) (sy) << R2PVS_IN_Y_SHIFT) | \
     ((unsigned long) (sz) << R2PVS_IN_Z_SHIFT) | ((unsigned long) (sw) << R2PVS_IN_W_SHIFT) | \
     ((unsigned long) (negmask) << 25) | (unsigned long) (cls))

/* Mesa's fillers (r200_vertprog.c UNUSED_SRC_n, ZERO_SRC_n), which the
 * card has only ever been fed: an UNUSED slot is the PREVIOUS source with
 * its class set to NONE (low four bits = 9); a ZERO slot is the previous
 * source with every selector ZERO (class and index kept). MOV is ADD
 * src0 + ZERO(src0), with src2 = UNUSED(src1). */
#define R2PVS_UNUSED(prev)  (((unsigned long) (prev) & ~15UL) | 9UL)
#define R2PVS_ZERO(prev) \
    (((unsigned long) (prev) & ~(0xfffUL << R2PVS_IN_X_SHIFT)) | \
     ((unsigned long) R2PVS_SEL_ZERO << R2PVS_IN_X_SHIFT) | ((unsigned long) R2PVS_SEL_ZERO << R2PVS_IN_Y_SHIFT) | \
     ((unsigned long) R2PVS_SEL_ZERO << R2PVS_IN_Z_SHIFT) | ((unsigned long) R2PVS_SEL_ZERO << R2PVS_IN_W_SHIFT))
/* (kept for anything already written against it; prefer R2PVS_UNUSED) */
#define R2PVS_SRC_UNUSED \
    R2PVS_MAKE_SRC(0, R2PVS_SEL_ONE, R2PVS_SEL_ONE, R2PVS_SEL_ONE, R2PVS_SEL_ONE, R2PVS_IN_CLASS_NONE, 0)

/* --- the vertex inputs a v1 program may read (fglrx's fixed assignment for
 *     the conventional attributes, Mesa r200_translate_vertex_program).
 *     Generic attributes are not in v1. ------------------------------------ */
#define R2PVS_IN_POS        0
#define R2PVS_IN_NORMAL     1
#define R2PVS_IN_COLOR0     2
#define R2PVS_IN_COLOR1     3
#define R2PVS_IN_TEX0       6       /* .. TEX5 = 11 */
#define R2PVS_IN_FOG        15

/* ========================================================================
 * The RVP blob: a vertex program compiled on the host (tools/vpcompile.py).
 * Big-endian, 32-bit aligned, in this order:
 *
 *   struct header        (RVP_HDR_SIZE bytes, fields below)
 *   instructions         ninstr x 4 dwords (the four PVS dwords above)
 *   bindings             nbind x 2 dwords (RVP_BIND_* below)
 *   constants            nconst x 4 IEEE single floats
 *   source text          text_len bytes (the ARB_vertex_program text it
 *                        was compiled from, for other implementations;
 *                        padded with NULs to a multiple of 4)
 *
 * Header (dword offsets):
 *   0  magic      RVP_MAGIC
 *   1  version    (RVP_VERSION << 16) | RVP_HDR_SIZE
 *   2  ninstr     << 16 | nparams   (instructions 1..128; parameter vectors
 *                                    the program reads, 0..192 -- what
 *                                    VAP_PVS_CNTL_2's count gets)
 *   3  pos_end    << 16 | nbind     (VAP_PVS_CNTL_1's POS_END: the index
 *                                    of the LAST instruction writing
 *                                    result.position, as Mesa sets it)
 *   4  nconst     << 16 | 0
 *   5  inputs     RVP_IN_* bits: the conventional attributes it reads
 *   6  outputs    RVP_OUT_* bits: what it writes (POS always)
 *   7  text_len   bytes of source text
 *   8..9          reserved, 0
 * ======================================================================== */

#define RVP_MAGIC       0x52565031UL    /* 'RVP1' */
#define RVP_VERSION     1
#define RVP_HDR_SIZE    40              /* 10 dwords */

#define RVP_IN_POS      (1UL << 0)
#define RVP_IN_NORMAL   (1UL << 1)
#define RVP_IN_COLOR0   (1UL << 2)
#define RVP_IN_COLOR1   (1UL << 3)
#define RVP_IN_FOG      (1UL << 4)
#define RVP_IN_TEX0     (1UL << 8)      /* .. TEX5 = bit 13 */

#define RVP_OUT_POS     (1UL << 0)
#define RVP_OUT_COLOR0  (1UL << 1)
#define RVP_OUT_COLOR1  (1UL << 2)
#define RVP_OUT_FOGC    (1UL << 3)
#define RVP_OUT_PSIZE   (1UL << 4)
#define RVP_OUT_TEX0    (1UL << 8)      /* .. TEX5 = bit 13 */

/* A binding fills one parameter vector before a draw. Dword 0:
 * (param << 16) | kind; dword 1: (a << 16) | b. */
#define RVP_BIND_CONST      1   /* a = index into the constants table */
#define RVP_BIND_LOCAL      2   /* a = program.local[a] (0..95) */
#define RVP_BIND_ENV        3   /* a = program.env[a] (0..95) */
#define RVP_BIND_MATRIX     4   /* a = RVP_MTX_*, b = row (0..3) | RVP_MTX_* flags */

#define RVP_MTX_MODELVIEW   0
#define RVP_MTX_PROJECTION  1
#define RVP_MTX_MVP         2
#define RVP_MTX_TEXTURE0    3   /* .. TEXTURE5 = 8 */
#define RVP_MTXF_INVERSE    0x10
#define RVP_MTXF_TRANSPOSE  0x20  /* invtrans = both */

/* Reading the blob on any host */
#define RVP_GET32(p, i) \
    (((unsigned long) ((const unsigned char *) (p))[4 * (i)] << 24) | \
     ((unsigned long) ((const unsigned char *) (p))[4 * (i) + 1] << 16) | \
     ((unsigned long) ((const unsigned char *) (p))[4 * (i) + 2] << 8) | \
     (unsigned long) ((const unsigned char *) (p))[4 * (i) + 3])
#define RVP_HI(v)       (((v) >> 16) & 0xffffUL)
#define RVP_LO(v)       ((v) & 0xffffUL)

#endif /* R2PVS_H */
