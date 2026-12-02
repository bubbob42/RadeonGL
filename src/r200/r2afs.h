/*
 * r2afs.h -- the R200's pixel pipeline as ATI_fragment_shader drives it:
 * the contract between the parts written separately on branch dx81shaders
 * (2026-12-03; docs/concept-shaders-2026-11.md, phase 4):
 *   src/core/fshader.c     ATI_fragment_shader's calls -> a register image
 *   test/host/r200sim.c    runs the two passes on the host (pixel tests)
 *   src/r200/r2check.c     lets the shader's registers through
 *   src/core + lib         sends a bound shader (dx81shaders.library)
 * The register meanings are Mesa's (r200_reg.h, r200_fragshader.c, Mesa
 * amber); the definitions below are copied from r200_reg.h unchanged,
 * under its licence:
 *
 *   Copyright (C) The Weather Channel, Inc.  2002.  All Rights Reserved.
 *   The Weather Channel (TM) funded Tungsten Graphics to develop the
 *   initial release of the Radeon 8500 driver under the XFree86 license.
 *   This notice must be preserved.
 *   Permission is hereby granted, free of charge, to any person obtaining
 *   a copy of this software and associated documentation files (the
 *   "Software"), to deal in the Software without restriction, including
 *   without limitation the rights to use, copy, modify, merge, publish,
 *   distribute, sublicense, and/or sell copies of the Software, and to
 *   permit persons to whom the Software is furnished to do so, subject to
 *   the following conditions: The above copyright notice and this
 *   permission notice (including the next paragraph) shall be included in
 *   all copies or substantial portions of the Software.
 *   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 *   EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 *   MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 *   IN NO EVENT SHALL THE COPYRIGHT OWNER(S) AND/OR ITS SUPPLIERS BE
 *   LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
 *   OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
 *   WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * Plain C89 (68k library GCC and SAS/C, host tests). The R200_ names do
 * not clash with RadeonGL's own r200reg.h (R_ prefix).
 */

#ifndef R2AFS_H
#define R2AFS_H


/* --- PP_CNTL: texture and blend enables, multi-pass (r200_reg.h lines 160-176) --- */
#define     R200_TEX_2_ENABLE                         0x00000040
#define     R200_TEX_3_ENABLE                         0x00000080
#define     R200_TEX_4_ENABLE                         0x00000100
#define     R200_TEX_5_ENABLE                         0x00000200
#define     R200_TEX_ENABLE_MASK                      0x000003f0
#define     R200_FILTER_ROUND_MODE_MASK               0x00000400
#define     R200_TEX_BLEND_7_ENABLE                   0x00000800
#define     R200_TEX_BLEND_0_ENABLE                   0x00001000
#define     R200_TEX_BLEND_1_ENABLE                   0x00002000
#define     R200_TEX_BLEND_2_ENABLE                   0x00004000
#define     R200_TEX_BLEND_3_ENABLE                   0x00008000
#define     R200_TEX_BLEND_4_ENABLE                   0x00010000
#define     R200_TEX_BLEND_5_ENABLE                   0x00020000
#define     R200_TEX_BLEND_6_ENABLE                   0x00040000
#define     R200_TEX_BLEND_ENABLE_MASK                0x0007f800
#define     R200_TEX_BLEND_0_ENABLE_SHIFT             (12)
#define     R200_MULTI_PASS_ENABLE                    0x00080000

/* --- PP_TXFORMAT: coordinate routing, lookup disable; PP_TXFORMAT_X: coordinate kind (r200_reg.h lines 905-951) --- */
#define     R200_TXFORMAT_WIDTH_SHIFT        8
#define     R200_TXFORMAT_HEIGHT_MASK        (15 << 12)
#define     R200_TXFORMAT_HEIGHT_SHIFT       12
#define     R200_TXFORMAT_F5_WIDTH_MASK      (15 << 16)	/* cube face 5 */
#define     R200_TXFORMAT_F5_WIDTH_SHIFT     16
#define     R200_TXFORMAT_F5_HEIGHT_MASK     (15 << 20)
#define     R200_TXFORMAT_F5_HEIGHT_SHIFT    20
#define     R200_TXFORMAT_ST_ROUTE_STQ0      (0  << 24)
#define     R200_TXFORMAT_ST_ROUTE_STQ1      (1  << 24)
#define     R200_TXFORMAT_ST_ROUTE_STQ2      (2  << 24)
#define     R200_TXFORMAT_ST_ROUTE_STQ3      (3  << 24)
#define     R200_TXFORMAT_ST_ROUTE_STQ4      (4  << 24)
#define     R200_TXFORMAT_ST_ROUTE_STQ5      (5  << 24)
#define     R200_TXFORMAT_ST_ROUTE_MASK      (7  << 24)
#define     R200_TXFORMAT_ST_ROUTE_SHIFT     24
#define     R200_TXFORMAT_LOOKUP_DISABLE     (1  << 27)
#define     R200_TXFORMAT_ALPHA_MASK_ENABLE  (1  << 28)
#define     R200_TXFORMAT_CHROMA_KEY_ENABLE  (1  << 29)
#define     R200_TXFORMAT_CUBIC_MAP_ENABLE   (1  << 30)
#define R200_PP_TXFORMAT_X_0              0x2c08
#define     R200_DEPTH_LOG2_MASK                      (0xf << 0)
#define     R200_DEPTH_LOG2_SHIFT                     0
#define     R200_VOLUME_FILTER_SHIFT                  4
#define     R200_VOLUME_FILTER_MASK                   (1 << 4)
#define     R200_VOLUME_FILTER_NEAREST                (0 << 4)
#define     R200_VOLUME_FILTER_LINEAR                 (1 << 4)
#define     R200_WRAPEN_Q                             (1  << 8)
#define     R200_CLAMP_Q_WRAP                         (0  << 9)
#define     R200_CLAMP_Q_MIRROR                       (1  << 9)
#define     R200_CLAMP_Q_CLAMP_LAST                   (2  << 9)
#define     R200_CLAMP_Q_MIRROR_CLAMP_LAST            (3  << 9)
#define     R200_CLAMP_Q_CLAMP_BORDER                 (4  << 9)
#define     R200_CLAMP_Q_MIRROR_CLAMP_BORDER          (5  << 9)
#define     R200_CLAMP_Q_CLAMP_GL                     (6  << 9)
#define     R200_CLAMP_Q_MIRROR_CLAMP_GL              (7  << 9)
#define     R200_CLAMP_Q_MASK                         (7  << 9)
#define     R200_MIN_MIP_LEVEL_MASK                   (0x0f << 12)
#define     R200_MIN_MIP_LEVEL_SHIFT                  12
#define     R200_TEXCOORD_NONPROJ                     (0  << 16)
#define     R200_TEXCOORD_CUBIC_ENV                   (1  << 16)
#define     R200_TEXCOORD_VOLUME                      (2  << 16)
#define     R200_TEXCOORD_PROJ                        (3  << 16)
#define     R200_TEXCOORD_DEPTH                       (4  << 16)
#define     R200_TEXCOORD_1D_PROJ                     (5  << 16)
#define     R200_TEXCOORD_1D                          (6  << 16)
#define     R200_TEXCOORD_ZERO                        (7  << 16)
#define     R200_TEXCOORD_MASK                        (7  << 16)

/* --- PP_TXMULTI_CTL_n and PP_CNTL_X (reverse engineered from fglrx by Mesa) (r200_reg.h lines 979-1072) --- */
#define R200_PP_TXMULTI_CTL_0                  0x2c1c /* name from ddx, rest RE... */
#define     R200_PASS1_TXFORMAT_LOOKUP_DISABLE (1 << 0)
#define     R200_PASS1_TEXCOORD_NONPROJ        (0 << 1)
#define     R200_PASS1_TEXCOORD_CUBIC_ENV      (1 << 1)
#define     R200_PASS1_TEXCOORD_VOLUME         (2 << 1)
#define     R200_PASS1_TEXCOORD_PROJ           (3 << 1)
#define     R200_PASS1_TEXCOORD_DEPTH          (4 << 1)
#define     R200_PASS1_TEXCOORD_1D_PROJ        (5 << 1)
#define     R200_PASS1_TEXCOORD_1D             (6 << 1) /* pass1 texcoords only */
#define     R200_PASS1_TEXCOORD_ZERO           (7 << 1) /* verifed for 2d targets! */
#define     R200_PASS1_TEXCOORD_MASK           (7 << 1) /* assumed same values as for pass2 */
#define     R200_PASS1_ST_ROUTE_STQ0           (0 << 4)
#define     R200_PASS1_ST_ROUTE_STQ1           (1 << 4)
#define     R200_PASS1_ST_ROUTE_STQ2           (2 << 4)
#define     R200_PASS1_ST_ROUTE_STQ3           (3 << 4)
#define     R200_PASS1_ST_ROUTE_STQ4           (4 << 4)
#define     R200_PASS1_ST_ROUTE_STQ5           (5 << 4)
#define     R200_PASS1_ST_ROUTE_MASK           (7 << 4)
#define     R200_PASS1_ST_ROUTE_SHIFT          (4)
#define     R200_PASS2_COORDS_REG_0            (2 << 24)
#define     R200_PASS2_COORDS_REG_1            (3 << 24)
#define     R200_PASS2_COORDS_REG_2            (4 << 24)
#define     R200_PASS2_COORDS_REG_3            (5 << 24)
#define     R200_PASS2_COORDS_REG_4            (6 << 24)
#define     R200_PASS2_COORDS_REG_5            (7 << 24)
#define     R200_PASS2_COORDS_REG_MASK         (0x7 << 24)
#define     R200_PASS2_COORDS_REG_SHIFT        (24)
#define R200_PP_TXFILTER_1                0x2c20
#define R200_PP_TXFORMAT_1                0x2c24
#define R200_PP_TXFORMAT_X_1              0x2c28
#define R200_PP_TXSIZE_1                  0x2c2c
#define R200_PP_TXPITCH_1                 0x2c30
#define R200_PP_BORDER_COLOR_1            0x2c34
#define R200_PP_CUBIC_FACES_1             0x2c38
#define R200_PP_TXMULTI_CTL_1             0x2c3c
#define R200_PP_TXFILTER_2                0x2c40
#define R200_PP_TXFORMAT_2                0x2c44
#define R200_PP_TXSIZE_2                  0x2c4c
#define R200_PP_TXFORMAT_X_2              0x2c48
#define R200_PP_TXPITCH_2                 0x2c50
#define R200_PP_BORDER_COLOR_2            0x2c54
#define R200_PP_CUBIC_FACES_2             0x2c58
#define R200_PP_TXMULTI_CTL_2             0x2c5c
#define R200_PP_TXFILTER_3                0x2c60
#define R200_PP_TXFORMAT_3                0x2c64
#define R200_PP_TXSIZE_3                  0x2c6c
#define R200_PP_TXFORMAT_X_3              0x2c68
#define R200_PP_TXPITCH_3                 0x2c70
#define R200_PP_BORDER_COLOR_3            0x2c74
#define R200_PP_CUBIC_FACES_3             0x2c78
#define R200_PP_TXMULTI_CTL_3             0x2c7c
#define R200_PP_TXFILTER_4                0x2c80
#define R200_PP_TXFORMAT_4                0x2c84
#define R200_PP_TXSIZE_4                  0x2c8c
#define R200_PP_TXFORMAT_X_4              0x2c88
#define R200_PP_TXPITCH_4                 0x2c90
#define R200_PP_BORDER_COLOR_4            0x2c94
#define R200_PP_CUBIC_FACES_4             0x2c98
#define R200_PP_TXMULTI_CTL_4             0x2c9c
#define R200_PP_TXFILTER_5                0x2ca0
#define R200_PP_TXFORMAT_5                0x2ca4
#define R200_PP_TXSIZE_5                  0x2cac
#define R200_PP_TXFORMAT_X_5              0x2ca8
#define R200_PP_TXPITCH_5                 0x2cb0
#define R200_PP_BORDER_COLOR_5            0x2cb4
#define R200_PP_CUBIC_FACES_5             0x2cb8
#define R200_PP_TXMULTI_CTL_5             0x2cbc
#define R200_PP_CNTL_X             0x2cc4  /* Reveree engineered from fglrx */
#define     R200_PPX_TEX_0_ENABLE      (1 <<  0)
#define     R200_PPX_TEX_1_ENABLE      (1 <<  1)
#define     R200_PPX_TEX_2_ENABLE      (1 <<  2)
#define     R200_PPX_TEX_3_ENABLE      (1 <<  3)
#define     R200_PPX_TEX_4_ENABLE      (1 <<  4)
#define     R200_PPX_TEX_5_ENABLE      (1 <<  5)
#define     R200_PPX_TEX_ENABLE_MASK   (0x3f << 0)
#define     R200_PPX_OUTPUT_REG_0      (1 <<  6)
#define     R200_PPX_OUTPUT_REG_1      (1 <<  7)
#define     R200_PPX_OUTPUT_REG_2      (1 <<  8)
#define     R200_PPX_OUTPUT_REG_3      (1 <<  9)
#define     R200_PPX_OUTPUT_REG_4      (1 << 10)
#define     R200_PPX_OUTPUT_REG_5      (1 << 11)
#define     R200_PPX_OUTPUT_REG_MASK   (0x3f << 6)
#define     R200_PPX_OUTPUT_REG_0_SHIFT (6)
#define     R200_PPX_PFS_INST0_ENABLE  (1 << 12)
#define     R200_PPX_PFS_INST1_ENABLE  (1 << 13)
#define     R200_PPX_PFS_INST2_ENABLE  (1 << 14)
#define     R200_PPX_PFS_INST3_ENABLE  (1 << 15)
#define     R200_PPX_PFS_INST4_ENABLE  (1 << 16)
#define     R200_PPX_PFS_INST5_ENABLE  (1 << 17)
#define     R200_PPX_PFS_INST6_ENABLE  (1 << 18)
#define     R200_PPX_PFS_INST7_ENABLE  (1 << 19)
#define     R200_PPX_PFS_INST_ENABLE_MASK (0xff << 12)
#define     R200_PPX_FPS_INST0_ENABLE_SHIFT (12)

/* --- PP_TFACTOR_n and the combiner slots PP_TXCBLEND/2, PP_TXABLEND/2 0..15 (r200_reg.h lines 1124-1475) --- */
#define R200_PP_TFACTOR_0                 0x2ee0
#define R200_PP_TFACTOR_1                 0x2ee4
#define R200_PP_TFACTOR_2                 0x2ee8
#define R200_PP_TFACTOR_3                 0x2eec
#define R200_PP_TFACTOR_4                 0x2ef0
#define R200_PP_TFACTOR_5                 0x2ef4
#define R200_PP_TFACTOR_6                 0x2ef8
#define R200_PP_TFACTOR_7                 0x2efc
#define R200_PP_TXCBLEND_0                0x2f00
#define     R200_TXC_ARG_A_ZERO                (0)
#define     R200_TXC_ARG_A_CURRENT_COLOR       (2)
#define     R200_TXC_ARG_A_CURRENT_ALPHA       (3)
#define     R200_TXC_ARG_A_DIFFUSE_COLOR       (4)
#define     R200_TXC_ARG_A_DIFFUSE_ALPHA       (5)
#define     R200_TXC_ARG_A_SPECULAR_COLOR      (6)
#define     R200_TXC_ARG_A_SPECULAR_ALPHA      (7)
#define     R200_TXC_ARG_A_TFACTOR_COLOR       (8)
#define     R200_TXC_ARG_A_TFACTOR_ALPHA       (9)
#define     R200_TXC_ARG_A_R0_COLOR            (10)
#define     R200_TXC_ARG_A_R0_ALPHA            (11)
#define     R200_TXC_ARG_A_R1_COLOR            (12)
#define     R200_TXC_ARG_A_R1_ALPHA            (13)
#define     R200_TXC_ARG_A_R2_COLOR            (14)
#define     R200_TXC_ARG_A_R2_ALPHA            (15)
#define     R200_TXC_ARG_A_R3_COLOR            (16)
#define     R200_TXC_ARG_A_R3_ALPHA            (17)
#define     R200_TXC_ARG_A_R4_COLOR            (18)
#define     R200_TXC_ARG_A_R4_ALPHA            (19)
#define     R200_TXC_ARG_A_R5_COLOR            (20)
#define     R200_TXC_ARG_A_R5_ALPHA            (21)
#define     R200_TXC_ARG_A_TFACTOR1_COLOR      (26)
#define     R200_TXC_ARG_A_TFACTOR1_ALPHA      (27)
#define     R200_TXC_ARG_A_MASK			(31 << 0)
#define     R200_TXC_ARG_A_SHIFT			0
#define     R200_TXC_ARG_B_ZERO                (0<<5)
#define     R200_TXC_ARG_B_CURRENT_COLOR       (2<<5)
#define     R200_TXC_ARG_B_CURRENT_ALPHA       (3<<5)
#define     R200_TXC_ARG_B_DIFFUSE_COLOR       (4<<5)
#define     R200_TXC_ARG_B_DIFFUSE_ALPHA       (5<<5)
#define     R200_TXC_ARG_B_SPECULAR_COLOR      (6<<5)
#define     R200_TXC_ARG_B_SPECULAR_ALPHA      (7<<5)
#define     R200_TXC_ARG_B_TFACTOR_COLOR       (8<<5)
#define     R200_TXC_ARG_B_TFACTOR_ALPHA       (9<<5)
#define     R200_TXC_ARG_B_R0_COLOR            (10<<5)
#define     R200_TXC_ARG_B_R0_ALPHA            (11<<5)
#define     R200_TXC_ARG_B_R1_COLOR            (12<<5)
#define     R200_TXC_ARG_B_R1_ALPHA            (13<<5)
#define     R200_TXC_ARG_B_R2_COLOR            (14<<5)
#define     R200_TXC_ARG_B_R2_ALPHA            (15<<5)
#define     R200_TXC_ARG_B_R3_COLOR            (16<<5)
#define     R200_TXC_ARG_B_R3_ALPHA            (17<<5)
#define     R200_TXC_ARG_B_R4_COLOR            (18<<5)
#define     R200_TXC_ARG_B_R4_ALPHA            (19<<5)
#define     R200_TXC_ARG_B_R5_COLOR            (20<<5)
#define     R200_TXC_ARG_B_R5_ALPHA            (21<<5)
#define     R200_TXC_ARG_B_TFACTOR1_COLOR      (26<<5)
#define     R200_TXC_ARG_B_TFACTOR1_ALPHA      (27<<5)
#define     R200_TXC_ARG_B_MASK			(31 << 5)
#define     R200_TXC_ARG_B_SHIFT			5
#define     R200_TXC_ARG_C_ZERO                (0<<10)
#define     R200_TXC_ARG_C_CURRENT_COLOR       (2<<10)
#define     R200_TXC_ARG_C_CURRENT_ALPHA       (3<<10)
#define     R200_TXC_ARG_C_DIFFUSE_COLOR       (4<<10)
#define     R200_TXC_ARG_C_DIFFUSE_ALPHA       (5<<10)
#define     R200_TXC_ARG_C_SPECULAR_COLOR      (6<<10)
#define     R200_TXC_ARG_C_SPECULAR_ALPHA      (7<<10)
#define     R200_TXC_ARG_C_TFACTOR_COLOR       (8<<10)
#define     R200_TXC_ARG_C_TFACTOR_ALPHA       (9<<10)
#define     R200_TXC_ARG_C_R0_COLOR            (10<<10)
#define     R200_TXC_ARG_C_R0_ALPHA            (11<<10)
#define     R200_TXC_ARG_C_R1_COLOR            (12<<10)
#define     R200_TXC_ARG_C_R1_ALPHA            (13<<10)
#define     R200_TXC_ARG_C_R2_COLOR            (14<<10)
#define     R200_TXC_ARG_C_R2_ALPHA            (15<<10)
#define     R200_TXC_ARG_C_R3_COLOR            (16<<10)
#define     R200_TXC_ARG_C_R3_ALPHA            (17<<10)
#define     R200_TXC_ARG_C_R4_COLOR            (18<<10)
#define     R200_TXC_ARG_C_R4_ALPHA            (19<<10)
#define     R200_TXC_ARG_C_R5_COLOR            (20<<10)
#define     R200_TXC_ARG_C_R5_ALPHA            (21<<10)
#define     R200_TXC_ARG_C_TFACTOR1_COLOR      (26<<10)
#define     R200_TXC_ARG_C_TFACTOR1_ALPHA      (27<<10)
#define     R200_TXC_ARG_C_MASK			(31 << 10)
#define     R200_TXC_ARG_C_SHIFT			10
#define     R200_TXC_COMP_ARG_A                    (1 << 16)
#define     R200_TXC_COMP_ARG_A_SHIFT              (16)
#define     R200_TXC_BIAS_ARG_A                    (1 << 17)
#define     R200_TXC_SCALE_ARG_A                   (1 << 18)
#define     R200_TXC_NEG_ARG_A                     (1 << 19)
#define     R200_TXC_COMP_ARG_B                    (1 << 20)
#define     R200_TXC_COMP_ARG_B_SHIFT              (20)
#define     R200_TXC_BIAS_ARG_B                    (1 << 21)
#define     R200_TXC_SCALE_ARG_B                   (1 << 22)
#define     R200_TXC_NEG_ARG_B                     (1 << 23)
#define     R200_TXC_COMP_ARG_C                    (1 << 24)
#define     R200_TXC_COMP_ARG_C_SHIFT              (24)
#define     R200_TXC_BIAS_ARG_C                    (1 << 25)
#define     R200_TXC_SCALE_ARG_C                   (1 << 26)
#define     R200_TXC_NEG_ARG_C                     (1 << 27)
#define     R200_TXC_OP_MADD                        (0 << 28)
#define     R200_TXC_OP_CND0                       (2 << 28)
#define     R200_TXC_OP_LERP                       (3 << 28)
#define     R200_TXC_OP_DOT3                       (4 << 28)
#define     R200_TXC_OP_DOT4                       (5 << 28)
#define     R200_TXC_OP_CONDITIONAL                (6 << 28)
#define     R200_TXC_OP_DOT2_ADD                   (7 << 28)
#define     R200_TXC_OP_MASK                       (7 << 28)
#define R200_PP_TXCBLEND2_0                0x2f04
#define     R200_TXC_TFACTOR_SEL_SHIFT             0
#define     R200_TXC_TFACTOR_SEL_MASK              0x7
#define     R200_TXC_TFACTOR1_SEL_SHIFT            4
#define     R200_TXC_TFACTOR1_SEL_MASK             (0x7 << 4)
#define     R200_TXC_SCALE_SHIFT                   8
#define     R200_TXC_SCALE_MASK                    (7 << 8)
#define     R200_TXC_SCALE_1X                      (0 << 8)
#define     R200_TXC_SCALE_2X                      (1 << 8)
#define     R200_TXC_SCALE_4X                      (2 << 8)
#define     R200_TXC_SCALE_8X                      (3 << 8)
#define     R200_TXC_SCALE_INV2                    (5 << 8)
#define     R200_TXC_SCALE_INV4                    (6 << 8)
#define     R200_TXC_SCALE_INV8                    (7 << 8)
#define     R200_TXC_CLAMP_SHIFT                   12
#define     R200_TXC_CLAMP_MASK                    (3 << 12)
#define     R200_TXC_CLAMP_WRAP                    (0 << 12)
#define     R200_TXC_CLAMP_0_1                     (1 << 12)
#define     R200_TXC_CLAMP_8_8                     (2 << 12)
#define     R200_TXC_OUTPUT_REG_SHIFT              16
#define     R200_TXC_OUTPUT_REG_MASK               (7 << 16)
#define     R200_TXC_OUTPUT_REG_NONE               (0 << 16)
#define     R200_TXC_OUTPUT_REG_R0                 (1 << 16)
#define     R200_TXC_OUTPUT_REG_R1                 (2 << 16)
#define     R200_TXC_OUTPUT_REG_R2                 (3 << 16)
#define     R200_TXC_OUTPUT_REG_R3                 (4 << 16)
#define     R200_TXC_OUTPUT_REG_R4                 (5 << 16)
#define     R200_TXC_OUTPUT_REG_R5                 (6 << 16)
#define     R200_TXC_OUTPUT_MASK_MASK              (7 << 20)
#define     R200_TXC_OUTPUT_MASK_RGB               (0 << 20)
#define     R200_TXC_OUTPUT_MASK_RG                (1 << 20)
#define     R200_TXC_OUTPUT_MASK_RB                (2 << 20)
#define     R200_TXC_OUTPUT_MASK_R                 (3 << 20)
#define     R200_TXC_OUTPUT_MASK_GB                (4 << 20)
#define     R200_TXC_OUTPUT_MASK_G                 (5 << 20)
#define     R200_TXC_OUTPUT_MASK_B                 (6 << 20)
#define     R200_TXC_OUTPUT_MASK_NONE              (7 << 20)
#define     R200_TXC_OUTPUT_ROTATE_RGB             (0 << 24)
#define     R200_TXC_OUTPUT_ROTATE_ARG             (1 << 24)
#define     R200_TXC_OUTPUT_ROTATE_GBA             (2 << 24)
#define     R200_TXC_OUTPUT_ROTATE_RGA             (3 << 24)
#define     R200_TXC_REPL_NORMAL                   0
#define     R200_TXC_REPL_RED                      1
#define     R200_TXC_REPL_GREEN                    2
#define     R200_TXC_REPL_BLUE                     3
#define     R200_TXC_REPL_ARG_A_SHIFT              26
#define     R200_TXC_REPL_ARG_A_MASK               (3 << 26)
#define     R200_TXC_REPL_ARG_B_SHIFT              28
#define     R200_TXC_REPL_ARG_B_MASK               (3 << 28)
#define     R200_TXC_REPL_ARG_C_SHIFT              30
#define     R200_TXC_REPL_ARG_C_MASK               (3 << 30)
#define R200_PP_TXABLEND_0                0x2f08
#define     R200_TXA_ARG_A_ZERO              (0)
#define     R200_TXA_ARG_A_CURRENT_ALPHA     (2) /* guess */
#define     R200_TXA_ARG_A_CURRENT_BLUE      (3) /* guess */
#define     R200_TXA_ARG_A_DIFFUSE_ALPHA     (4)
#define     R200_TXA_ARG_A_DIFFUSE_BLUE      (5)
#define     R200_TXA_ARG_A_SPECULAR_ALPHA    (6)
#define     R200_TXA_ARG_A_SPECULAR_BLUE     (7)
#define     R200_TXA_ARG_A_TFACTOR_ALPHA     (8)
#define     R200_TXA_ARG_A_TFACTOR_BLUE      (9)
#define     R200_TXA_ARG_A_R0_ALPHA          (10)
#define     R200_TXA_ARG_A_R0_BLUE           (11)
#define     R200_TXA_ARG_A_R1_ALPHA          (12)
#define     R200_TXA_ARG_A_R1_BLUE           (13)
#define     R200_TXA_ARG_A_R2_ALPHA          (14)
#define     R200_TXA_ARG_A_R2_BLUE           (15)
#define     R200_TXA_ARG_A_R3_ALPHA          (16)
#define     R200_TXA_ARG_A_R3_BLUE           (17)
#define     R200_TXA_ARG_A_R4_ALPHA          (18)
#define     R200_TXA_ARG_A_R4_BLUE           (19)
#define     R200_TXA_ARG_A_R5_ALPHA          (20)
#define     R200_TXA_ARG_A_R5_BLUE           (21)
#define     R200_TXA_ARG_A_TFACTOR1_ALPHA    (26)
#define     R200_TXA_ARG_A_TFACTOR1_BLUE     (27)
#define     R200_TXA_ARG_A_MASK			(31 << 0)
#define     R200_TXA_ARG_A_SHIFT			0
#define     R200_TXA_ARG_B_ZERO              (0<<5)
#define     R200_TXA_ARG_B_CURRENT_ALPHA     (2<<5) /* guess */
#define     R200_TXA_ARG_B_CURRENT_BLUE      (3<<5) /* guess */
#define     R200_TXA_ARG_B_DIFFUSE_ALPHA     (4<<5)
#define     R200_TXA_ARG_B_DIFFUSE_BLUE      (5<<5)
#define     R200_TXA_ARG_B_SPECULAR_ALPHA    (6<<5)
#define     R200_TXA_ARG_B_SPECULAR_BLUE     (7<<5)
#define     R200_TXA_ARG_B_TFACTOR_ALPHA     (8<<5)
#define     R200_TXA_ARG_B_TFACTOR_BLUE      (9<<5)
#define     R200_TXA_ARG_B_R0_ALPHA          (10<<5)
#define     R200_TXA_ARG_B_R0_BLUE           (11<<5)
#define     R200_TXA_ARG_B_R1_ALPHA          (12<<5)
#define     R200_TXA_ARG_B_R1_BLUE           (13<<5)
#define     R200_TXA_ARG_B_R2_ALPHA          (14<<5)
#define     R200_TXA_ARG_B_R2_BLUE           (15<<5)
#define     R200_TXA_ARG_B_R3_ALPHA          (16<<5)
#define     R200_TXA_ARG_B_R3_BLUE           (17<<5)
#define     R200_TXA_ARG_B_R4_ALPHA          (18<<5)
#define     R200_TXA_ARG_B_R4_BLUE           (19<<5)
#define     R200_TXA_ARG_B_R5_ALPHA          (20<<5)
#define     R200_TXA_ARG_B_R5_BLUE           (21<<5)
#define     R200_TXA_ARG_B_TFACTOR1_ALPHA    (26<<5)
#define     R200_TXA_ARG_B_TFACTOR1_BLUE     (27<<5)
#define     R200_TXA_ARG_B_MASK			(31 << 5)
#define     R200_TXA_ARG_B_SHIFT			5
#define     R200_TXA_ARG_C_ZERO              (0<<10)
#define     R200_TXA_ARG_C_CURRENT_ALPHA     (2<<10) /* guess */
#define     R200_TXA_ARG_C_CURRENT_BLUE      (3<<10) /* guess */
#define     R200_TXA_ARG_C_DIFFUSE_ALPHA     (4<<10)
#define     R200_TXA_ARG_C_DIFFUSE_BLUE      (5<<10)
#define     R200_TXA_ARG_C_SPECULAR_ALPHA    (6<<10)
#define     R200_TXA_ARG_C_SPECULAR_BLUE     (7<<10)
#define     R200_TXA_ARG_C_TFACTOR_ALPHA     (8<<10)
#define     R200_TXA_ARG_C_TFACTOR_BLUE      (9<<10)
#define     R200_TXA_ARG_C_R0_ALPHA          (10<<10)
#define     R200_TXA_ARG_C_R0_BLUE           (11<<10)
#define     R200_TXA_ARG_C_R1_ALPHA          (12<<10)
#define     R200_TXA_ARG_C_R1_BLUE           (13<<10)
#define     R200_TXA_ARG_C_R2_ALPHA          (14<<10)
#define     R200_TXA_ARG_C_R2_BLUE           (15<<10)
#define     R200_TXA_ARG_C_R3_ALPHA          (16<<10)
#define     R200_TXA_ARG_C_R3_BLUE           (17<<10)
#define     R200_TXA_ARG_C_R4_ALPHA          (18<<10)
#define     R200_TXA_ARG_C_R4_BLUE           (19<<10)
#define     R200_TXA_ARG_C_R5_ALPHA          (20<<10)
#define     R200_TXA_ARG_C_R5_BLUE           (21<<10)
#define     R200_TXA_ARG_C_TFACTOR1_ALPHA    (26<<10)
#define     R200_TXA_ARG_C_TFACTOR1_BLUE     (27<<10)
#define     R200_TXA_ARG_C_MASK			(31 << 10)
#define     R200_TXA_ARG_C_SHIFT			10
#define     R200_TXA_COMP_ARG_A                    (1 << 16)
#define     R200_TXA_COMP_ARG_A_SHIFT              (16)
#define     R200_TXA_BIAS_ARG_A                    (1 << 17)
#define     R200_TXA_SCALE_ARG_A                   (1 << 18)
#define     R200_TXA_NEG_ARG_A                     (1 << 19)
#define     R200_TXA_COMP_ARG_B                    (1 << 20)
#define     R200_TXA_COMP_ARG_B_SHIFT              (20)
#define     R200_TXA_BIAS_ARG_B                    (1 << 21)
#define     R200_TXA_SCALE_ARG_B                   (1 << 22)
#define     R200_TXA_NEG_ARG_B                     (1 << 23)
#define     R200_TXA_COMP_ARG_C                    (1 << 24)
#define     R200_TXA_COMP_ARG_C_SHIFT              (24)
#define     R200_TXA_BIAS_ARG_C                    (1 << 25)
#define     R200_TXA_SCALE_ARG_C                   (1 << 26)
#define     R200_TXA_NEG_ARG_C                     (1 << 27)
#define     R200_TXA_OP_MADD                       (0 << 28)
#define     R200_TXA_OP_CND0                       (2 << 28)
#define     R200_TXA_OP_LERP                       (3 << 28)
#define     R200_TXA_OP_CONDITIONAL                (6 << 28)
#define     R200_TXA_OP_MASK                       (7 << 28)
#define R200_PP_TXABLEND2_0                0x2f0c
#define     R200_TXA_TFACTOR_SEL_SHIFT             0
#define     R200_TXA_TFACTOR_SEL_MASK              0x7
#define     R200_TXA_TFACTOR1_SEL_SHIFT            4
#define     R200_TXA_TFACTOR1_SEL_MASK             (0x7 << 4)
#define     R200_TXA_SCALE_SHIFT                   8
#define     R200_TXA_SCALE_MASK                    (7 << 8)
#define     R200_TXA_SCALE_1X                      (0 << 8)
#define     R200_TXA_SCALE_2X                      (1 << 8)
#define     R200_TXA_SCALE_4X                      (2 << 8)
#define     R200_TXA_SCALE_8X                      (3 << 8)
#define     R200_TXA_SCALE_INV2                    (5 << 8)
#define     R200_TXA_SCALE_INV4                    (6 << 8)
#define     R200_TXA_SCALE_INV8                    (7 << 8)
#define     R200_TXA_CLAMP_SHIFT                   12
#define     R200_TXA_CLAMP_MASK                    (3 << 12)
#define     R200_TXA_CLAMP_WRAP                    (0 << 12)
#define     R200_TXA_CLAMP_0_1                     (1 << 12)
#define     R200_TXA_CLAMP_8_8                     (2 << 12)
#define     R200_TXA_OUTPUT_REG_SHIFT              16
#define     R200_TXA_OUTPUT_REG_MASK               (7 << 16)
#define     R200_TXA_OUTPUT_REG_NONE               (0 << 16)
#define     R200_TXA_OUTPUT_REG_R0                 (1 << 16)
#define     R200_TXA_OUTPUT_REG_R1                 (2 << 16)
#define     R200_TXA_OUTPUT_REG_R2                 (3 << 16)
#define     R200_TXA_OUTPUT_REG_R3                 (4 << 16)
#define     R200_TXA_OUTPUT_REG_R4                 (5 << 16)
#define     R200_TXA_OUTPUT_REG_R5                 (6 << 16)
#define     R200_TXA_DOT_ALPHA                     (1 << 20)
#define     R200_TXA_REPL_NORMAL                   0
#define     R200_TXA_REPL_RED                      1
#define     R200_TXA_REPL_GREEN                    2
#define     R200_TXA_REPL_ARG_A_SHIFT              26
#define     R200_TXA_REPL_ARG_A_MASK               (3 << 26)
#define     R200_TXA_REPL_ARG_B_SHIFT              28
#define     R200_TXA_REPL_ARG_B_MASK               (3 << 28)
#define     R200_TXA_REPL_ARG_C_SHIFT              30
#define     R200_TXA_REPL_ARG_C_MASK               (3 << 30)
#define R200_PP_TXCBLEND_1                0x2f10
#define R200_PP_TXCBLEND2_1               0x2f14
#define R200_PP_TXABLEND_1                0x2f18
#define R200_PP_TXABLEND2_1               0x2f1c
#define R200_PP_TXCBLEND_2                0x2f20
#define R200_PP_TXCBLEND2_2               0x2f24
#define R200_PP_TXABLEND_2                0x2f28
#define R200_PP_TXABLEND2_2               0x2f2c
#define R200_PP_TXCBLEND_3                0x2f30
#define R200_PP_TXCBLEND2_3               0x2f34
#define R200_PP_TXABLEND_3                0x2f38
#define R200_PP_TXABLEND2_3               0x2f3c
#define R200_PP_TXCBLEND_4                0x2f40
#define R200_PP_TXCBLEND2_4               0x2f44
#define R200_PP_TXABLEND_4                0x2f48
#define R200_PP_TXABLEND2_4               0x2f4c
#define R200_PP_TXCBLEND_5                0x2f50
#define R200_PP_TXCBLEND2_5               0x2f54
#define R200_PP_TXABLEND_5                0x2f58
#define R200_PP_TXABLEND2_5               0x2f5c
#define R200_PP_TXCBLEND_6                0x2f60
#define R200_PP_TXCBLEND2_6               0x2f64
#define R200_PP_TXABLEND_6                0x2f68
#define R200_PP_TXABLEND2_6               0x2f6c
#define R200_PP_TXCBLEND_7                0x2f70
#define R200_PP_TXCBLEND2_7               0x2f74
#define R200_PP_TXABLEND_7                0x2f78
#define R200_PP_TXABLEND2_7               0x2f7c
#define R200_PP_TXCBLEND_8                0x2f80
#define R200_PP_TXCBLEND2_8               0x2f84
#define R200_PP_TXABLEND_8                0x2f88
#define R200_PP_TXABLEND2_8               0x2f8c
#define R200_PP_TXCBLEND_9                0x2f90
#define R200_PP_TXCBLEND2_9               0x2f94
#define R200_PP_TXABLEND_9                0x2f98
#define R200_PP_TXABLEND2_9               0x2f9c
#define R200_PP_TXCBLEND_10               0x2fa0
#define R200_PP_TXCBLEND2_10              0x2fa4
#define R200_PP_TXABLEND_10               0x2fa8
#define R200_PP_TXABLEND2_10              0x2fac
#define R200_PP_TXCBLEND_11               0x2fb0
#define R200_PP_TXCBLEND2_11              0x2fb4
#define R200_PP_TXABLEND_11               0x2fb8
#define R200_PP_TXABLEND2_11              0x2fbc
#define R200_PP_TXCBLEND_12               0x2fc0
#define R200_PP_TXCBLEND2_12              0x2fc4
#define R200_PP_TXABLEND_12               0x2fc8
#define R200_PP_TXABLEND2_12              0x2fcc
#define R200_PP_TXCBLEND_13               0x2fd0
#define R200_PP_TXCBLEND2_13              0x2fd4
#define R200_PP_TXABLEND_13               0x2fd8
#define R200_PP_TXABLEND2_13              0x2fdc
#define R200_PP_TXCBLEND_14               0x2fe0
#define R200_PP_TXCBLEND2_14              0x2fe4
#define R200_PP_TXABLEND_14               0x2fe8
#define R200_PP_TXABLEND2_14              0x2fec
#define R200_PP_TXCBLEND_15               0x2ff0
#define R200_PP_TXCBLEND2_15              0x2ff4
#define R200_PP_TXABLEND_15               0x2ff8
#define R200_PP_TXABLEND2_15              0x2ffc

/* ========================================================================
 * The register image of a compiled shader (src/core/fshader.c makes it,
 * the core sends it, the simulator and checker read the same registers).
 * As Mesa lays it out (r200_fragshader.c): a ONE-pass shader's arithmetic
 * goes to combiner slots 0..7; a TWO-pass shader's first pass to slots
 * 8..15 (PP_CNTL_X's PFS_INST bits enable them) and its second pass to
 * slots 0..7 (PP_CNTL's TEX_BLEND bits). v1: 2D textures only (no cube or
 * 3D coordinate kinds); constants as 8-bit PP_TFACTOR_n.
 * ======================================================================== */

#define R2AFS_PASSES        2
#define R2AFS_INST          8       /* arithmetic instructions per pass */
#define R2AFS_UNITS         6
#define R2AFS_REGS          6       /* GL_REG_0_ATI .. 5 */
#define R2AFS_CONSTS        8       /* GL_CON_0_ATI .. 7 */

struct R2AfsImage
{
    unsigned long passes;                       /* 1 or 2 */
    unsigned long ninst[R2AFS_PASSES];          /* per pass, 0..8 */
    /* per pass and instruction: PP_TXCBLEND, PP_TXCBLEND2, PP_TXABLEND,
     * PP_TXABLEND2 -- pass [passes - 1] goes to slots 0.., pass 0 of a
     * two-pass shader to slots 8.. */
    unsigned long blend[R2AFS_PASSES][R2AFS_INST][4];
    unsigned long pp_cntl;      /* the PP_CNTL bits it owns: MULTI_PASS_ENABLE, TEX_BLEND_n_ENABLE,
                                 * TEX_n_ENABLE of the units the last pass sets up */
    unsigned long pp_cntl_x;    /* PP_CNTL_X: PPX_TEX_n (first pass), PPX_OUTPUT_REG_n, PFS_INST_n */
    unsigned long txformat[R2AFS_UNITS];        /* R200_TXFORMAT_ST_ROUTE_MASK | LOOKUP_DISABLE bits */
    unsigned long txformat_x[R2AFS_UNITS];      /* R200_TEXCOORD_MASK bits */
    unsigned long txmulti[R2AFS_UNITS];         /* PP_TXMULTI_CTL_n */
    unsigned long samples;      /* bit n: unit n samples its texture (it must be enabled and bound) */
    unsigned long tfactor[R2AFS_CONSTS];        /* PP_TFACTOR_n, packed A R G B bytes */
    unsigned long stq_d3d;      /* bit n: unit n's third coordinate is r (RE_CNTL STQn_D3D) */
};

/* ATI_fragment_shader (registry.khronos.org ATI_fragment_shader.txt) */
#define R2AFS_GL_FRAGMENT_SHADER_ATI    0x8920UL
#define R2AFS_GL_REG_0_ATI              0x8921UL        /* .. REG_5 0x8926 */
#define R2AFS_GL_CON_0_ATI              0x8941UL        /* .. CON_7 0x8948 */
#define R2AFS_GL_MOV_ATI                0x8961UL
#define R2AFS_GL_ADD_ATI                0x8963UL
#define R2AFS_GL_MUL_ATI                0x8964UL
#define R2AFS_GL_SUB_ATI                0x8965UL
#define R2AFS_GL_DOT3_ATI               0x8966UL
#define R2AFS_GL_DOT4_ATI               0x8967UL
#define R2AFS_GL_MAD_ATI                0x8968UL
#define R2AFS_GL_LERP_ATI               0x8969UL
#define R2AFS_GL_CND_ATI                0x896AUL
#define R2AFS_GL_CND0_ATI               0x896BUL
#define R2AFS_GL_DOT2_ADD_ATI           0x896CUL
#define R2AFS_GL_SECONDARY_INTERPOLATOR_ATI 0x896DUL
#define R2AFS_GL_SWIZZLE_STR_ATI        0x8976UL
#define R2AFS_GL_SWIZZLE_STQ_ATI        0x8977UL
#define R2AFS_GL_SWIZZLE_STR_DR_ATI     0x8978UL
#define R2AFS_GL_SWIZZLE_STQ_DQ_ATI     0x8979UL
#define R2AFS_GL_RED_BIT_ATI            0x01UL
#define R2AFS_GL_GREEN_BIT_ATI          0x02UL
#define R2AFS_GL_BLUE_BIT_ATI           0x04UL
#define R2AFS_GL_2X_BIT_ATI             0x01UL          /* dstMod */
#define R2AFS_GL_4X_BIT_ATI             0x02UL
#define R2AFS_GL_8X_BIT_ATI             0x04UL
#define R2AFS_GL_HALF_BIT_ATI           0x08UL
#define R2AFS_GL_QUARTER_BIT_ATI        0x10UL
#define R2AFS_GL_EIGHTH_BIT_ATI         0x20UL
#define R2AFS_GL_SATURATE_BIT_ATI       0x40UL
#define R2AFS_GL_COMP_BIT_ATI           0x02UL          /* argMod (2X_BIT is 1 here too) */
#define R2AFS_GL_NEGATE_BIT_ATI         0x04UL
#define R2AFS_GL_BIAS_BIT_ATI           0x08UL

#endif /* R2AFS_H */

