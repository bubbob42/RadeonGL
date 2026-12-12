/*
 * gl31.h -- the values the core's minigl.library 31 calls take (core31.c,
 * 2026-12-12) that glconst.h, glextra.h and gl13.h do not define. Values
 * from the OpenGL registry; the same as the SDK's mgl/gl31.h
 * (tools/make_sdk31.py), which a client compiles against.
 */

#ifndef CORE_GL31_H
#define CORE_GL31_H

#ifndef GL_TEXTURE_BORDER_COLOR
#define GL_TEXTURE_BORDER_COLOR              0x1004UL
#endif
#ifndef GL_TEXTURE_PRIORITY
#define GL_TEXTURE_PRIORITY                  0x8066UL
#endif
#ifndef GL_TEXTURE_RESIDENT
#define GL_TEXTURE_RESIDENT                  0x8067UL
#endif
#ifndef GL_COLOR_TABLE_FORMAT
#define GL_COLOR_TABLE_FORMAT                0x80D8UL
#endif
#ifndef GL_COLOR_TABLE_WIDTH
#define GL_COLOR_TABLE_WIDTH                 0x80D9UL
#endif
#ifndef GL_COLOR_TABLE_RED_SIZE
#define GL_COLOR_TABLE_RED_SIZE              0x80DAUL
#endif
#ifndef GL_COLOR_TABLE_GREEN_SIZE
#define GL_COLOR_TABLE_GREEN_SIZE            0x80DBUL
#endif
#ifndef GL_COLOR_TABLE_BLUE_SIZE
#define GL_COLOR_TABLE_BLUE_SIZE             0x80DCUL
#endif
#ifndef GL_COLOR_TABLE_ALPHA_SIZE
#define GL_COLOR_TABLE_ALPHA_SIZE            0x80DDUL
#endif
#ifndef GL_COLOR_TABLE_LUMINANCE_SIZE
#define GL_COLOR_TABLE_LUMINANCE_SIZE        0x80DEUL
#endif
#ifndef GL_COLOR_TABLE_INTENSITY_SIZE
#define GL_COLOR_TABLE_INTENSITY_SIZE        0x80DFUL
#endif

#ifndef GL_LOGIC_OP_MODE
#define GL_LOGIC_OP_MODE                     0x0BF0UL
#endif
#ifndef GL_CLEAR
#define GL_CLEAR                             0x1500UL
#endif
#ifndef GL_COPY
#define GL_COPY                              0x1503UL
#endif
#ifndef GL_XOR
#define GL_XOR                               0x1506UL
#endif
#ifndef GL_SET
#define GL_SET                               0x150FUL
#endif
#ifndef GL_MAX_CLIP_PLANES
#define GL_MAX_CLIP_PLANES                   0x0D32UL
#endif

#ifndef GL_COMPRESSED_RGB_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGB_S3TC_DXT1_EXT      0x83F0UL
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT     0x83F1UL
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT3_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT     0x83F2UL
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT     0x83F3UL
#endif
#ifndef GL_NUM_COMPRESSED_TEXTURE_FORMATS
#define GL_NUM_COMPRESSED_TEXTURE_FORMATS    0x86A2UL
#endif
#ifndef GL_COMPRESSED_TEXTURE_FORMATS
#define GL_COMPRESSED_TEXTURE_FORMATS        0x86A3UL
#endif

/* M6: 3D textures (GL 1.2, EXT_texture3D) */
#ifndef GL_TEXTURE_3D
#define GL_TEXTURE_3D                        0x806FUL
#endif
#ifndef GL_TEXTURE_BINDING_3D
#define GL_TEXTURE_BINDING_3D                0x806AUL
#endif
#ifndef GL_MAX_3D_TEXTURE_SIZE
#define GL_MAX_3D_TEXTURE_SIZE               0x8073UL
#endif
#ifndef GL_TEXTURE_DEPTH
#define GL_TEXTURE_DEPTH                     0x8071UL
#endif
#ifndef GL_PACK_IMAGE_HEIGHT
#define GL_UNPACK_SKIP_IMAGES                0x806DUL
#define GL_UNPACK_IMAGE_HEIGHT               0x806EUL
#endif

/* M4: stencil (GL 1.1 4.1.5, EXT_stencil_wrap) */
#ifndef GL_KEEP
#define GL_KEEP                              0x1E00UL
#endif
#ifndef GL_INCR
#define GL_INCR                              0x1E02UL
#endif
#ifndef GL_DECR
#define GL_DECR                              0x1E03UL
#endif
#ifndef GL_INVERT
#define GL_INVERT                            0x150AUL
#endif
#ifndef GL_INCR_WRAP
#define GL_INCR_WRAP                         0x8507UL
#endif
#ifndef GL_DECR_WRAP
#define GL_DECR_WRAP                         0x8508UL
#endif
#ifndef GL_STENCIL_CLEAR_VALUE
#define GL_STENCIL_CLEAR_VALUE               0x0B91UL
#endif
#ifndef GL_STENCIL_FUNC
#define GL_STENCIL_FUNC                      0x0B92UL
#endif
#ifndef GL_STENCIL_VALUE_MASK
#define GL_STENCIL_VALUE_MASK                0x0B93UL
#endif
#ifndef GL_STENCIL_FAIL
#define GL_STENCIL_FAIL                      0x0B94UL
#endif
#ifndef GL_STENCIL_PASS_DEPTH_FAIL
#define GL_STENCIL_PASS_DEPTH_FAIL           0x0B95UL
#endif
#ifndef GL_STENCIL_PASS_DEPTH_PASS
#define GL_STENCIL_PASS_DEPTH_PASS           0x0B96UL
#endif
#ifndef GL_STENCIL_REF
#define GL_STENCIL_REF                       0x0B97UL
#endif
#ifndef GL_STENCIL_WRITEMASK
#define GL_STENCIL_WRITEMASK                 0x0B98UL
#endif
#ifndef GL_STENCIL_BITS
#define GL_STENCIL_BITS                      0x0D57UL
#endif

/* M9: GL_ARB_vertex_blend, GL_ARB_matrix_palette */
#ifndef GL_MAX_VERTEX_UNITS_ARB
#define GL_MAX_VERTEX_UNITS_ARB               0x86A4UL
#endif
#ifndef GL_ACTIVE_VERTEX_UNITS_ARB
#define GL_ACTIVE_VERTEX_UNITS_ARB            0x86A5UL
#endif
#ifndef GL_WEIGHT_SUM_UNITY_ARB
#define GL_WEIGHT_SUM_UNITY_ARB               0x86A6UL
#endif
#ifndef GL_VERTEX_BLEND_ARB
#define GL_VERTEX_BLEND_ARB                   0x86A7UL
#endif
#ifndef GL_CURRENT_WEIGHT_ARB
#define GL_CURRENT_WEIGHT_ARB                 0x86A8UL
#endif
#ifndef GL_WEIGHT_ARRAY_TYPE_ARB
#define GL_WEIGHT_ARRAY_TYPE_ARB              0x86A9UL
#endif
#ifndef GL_WEIGHT_ARRAY_STRIDE_ARB
#define GL_WEIGHT_ARRAY_STRIDE_ARB            0x86AAUL
#endif
#ifndef GL_WEIGHT_ARRAY_SIZE_ARB
#define GL_WEIGHT_ARRAY_SIZE_ARB              0x86ABUL
#endif
#ifndef GL_WEIGHT_ARRAY_POINTER_ARB
#define GL_WEIGHT_ARRAY_POINTER_ARB           0x86ACUL
#endif
#ifndef GL_WEIGHT_ARRAY_ARB
#define GL_WEIGHT_ARRAY_ARB                   0x86ADUL
#endif
#ifndef GL_MODELVIEW1_ARB
#define GL_MODELVIEW1_ARB                     0x850AUL
#endif
#ifndef GL_MODELVIEW2_ARB
#define GL_MODELVIEW2_ARB                     0x8722UL
#endif
#ifndef GL_MODELVIEW3_ARB
#define GL_MODELVIEW3_ARB                     0x8723UL
#endif
#ifndef GL_MATRIX_PALETTE_ARB
#define GL_MATRIX_PALETTE_ARB                 0x8840UL
#endif
#ifndef GL_MAX_MATRIX_PALETTE_STACK_DEPTH_ARB
#define GL_MAX_MATRIX_PALETTE_STACK_DEPTH_ARB 0x8841UL
#endif
#ifndef GL_MAX_PALETTE_MATRICES_ARB
#define GL_MAX_PALETTE_MATRICES_ARB           0x8842UL
#endif
#ifndef GL_CURRENT_PALETTE_MATRIX_ARB
#define GL_CURRENT_PALETTE_MATRIX_ARB         0x8843UL
#endif
#ifndef GL_MATRIX_INDEX_ARRAY_ARB
#define GL_MATRIX_INDEX_ARRAY_ARB             0x8844UL
#endif
#ifndef GL_CURRENT_MATRIX_INDEX_ARB
#define GL_CURRENT_MATRIX_INDEX_ARB           0x8845UL
#endif
#ifndef GL_MATRIX_INDEX_ARRAY_SIZE_ARB
#define GL_MATRIX_INDEX_ARRAY_SIZE_ARB        0x8846UL
#endif
#ifndef GL_MATRIX_INDEX_ARRAY_TYPE_ARB
#define GL_MATRIX_INDEX_ARRAY_TYPE_ARB        0x8847UL
#endif
#ifndef GL_MATRIX_INDEX_ARRAY_STRIDE_ARB
#define GL_MATRIX_INDEX_ARRAY_STRIDE_ARB      0x8848UL
#endif
#ifndef GL_MATRIX_INDEX_ARRAY_POINTER_ARB
#define GL_MATRIX_INDEX_ARRAY_POINTER_ARB     0x8849UL
#endif

#endif /* CORE_GL31_H */
