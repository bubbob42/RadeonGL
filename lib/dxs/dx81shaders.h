/*
 * dx81shaders.h -- dx81shaders.library: vertex programs on the ATI R200
 * (Radeon 8500/9000/9100/9200) through RadeonGL (2026-12-03, v1).
 *
 * The calls are ARB_vertex_program's, as library vectors (proto/
 * dx81shaders.h), acting on the calling task's current MiniGL context:
 *
 *     struct Library *DX81ShadersBase;
 *     ULONG prog;
 *
 *     DX81ShadersBase = OpenLibrary("dx81shaders.library", 1);
 *     if (DX81ShadersBase != NULL)        (NULL: not RadeonGL, or another
 *     {                                    RadeonGL release: draw without)
 *         dxsGenProgramsARB(1, &prog);
 *         dxsBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog);
 *         dxsProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL,
 *                             sizeof(blob), blob);
 *         dxsProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 0, v);
 *         dxsEnable(GL_VERTEX_PROGRAM_ARB);
 *         ... draw as usual: glBegin/glEnd, glDrawArrays, glDrawElements ...
 *         dxsDisable(GL_VERTEX_PROGRAM_ARB);
 *     }
 *
 * ATI_fragment_shader (the pixel side) works the same way: up to two passes
 * of up to 8 instructions, 6 texture reads a pass, dependent reads in the
 * second pass, 8 constants (8 bits a component):
 *
 *     s = dxsGenFragmentShadersATI(1);
 *     dxsBindFragmentShaderATI(s);
 *     dxsBeginFragmentShaderATI();
 *     dxsSampleMapATI(GL_REG_0_ATI, GL_TEXTURE0_ARB, GL_SWIZZLE_STR_ATI);
 *     dxsColorFragmentOp2ATI(GL_MUL_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE,
 *         GL_REG_0_ATI, GL_NONE, GL_NONE, GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
 *     dxsEndFragmentShaderATI();
 *     dxsEnable(GL_FRAGMENT_SHADER_ATI);
 *
 * v1: 2D textures; a unit the shader samples must have its texture enabled
 * (glEnable(GL_TEXTURE_2D) on that unit) and bound; texture coordinates
 * reach the shader for the units that have a texture enabled.
 *
 * Open it AFTER the MiniGL context exists, from the task that draws.
 * Errors go to glGetError(); dxsGetProgramErrorStringARB() says why a
 * program was refused.
 *
 * v1 PROGRAMS are compiled on the host from ARB_vertex_program text:
 *     python3 tools/vpcompile.py prog.vp -o prog.rvp     (or --c-array NAME)
 * and loaded with GL_PROGRAM_FORMAT_RVP_RGL (the text travels inside, for
 * other implementations). Limits: 64 instructions, 96 parameters, 12
 * temporaries. Inputs: vertex.position, vertex.normal, vertex.color
 * (primary) and vertex.texcoord[n].xy of the active texture units -- what
 * MiniGL's vertices carry. Display lists do not record the library's
 * calls; a list replayed while a program runs uses it.
 */

#ifndef DX81SHADERS_H
#define DX81SHADERS_H

#include <exec/types.h>

#ifndef GL_VERTEX_PROGRAM_ARB
#define GL_VERTEX_PROGRAM_ARB                   0x8620
#define GL_PROGRAM_FORMAT_ASCII_ARB             0x8875
#define GL_PROGRAM_LENGTH_ARB                   0x8627
#define GL_PROGRAM_FORMAT_ARB                   0x8876
#define GL_PROGRAM_BINDING_ARB                  0x8677
#define GL_PROGRAM_INSTRUCTIONS_ARB             0x88A0
#define GL_MAX_PROGRAM_INSTRUCTIONS_ARB         0x88A1
#define GL_MAX_PROGRAM_NATIVE_INSTRUCTIONS_ARB  0x88A3
#define GL_MAX_PROGRAM_TEMPORARIES_ARB          0x88A5
#define GL_MAX_PROGRAM_PARAMETERS_ARB           0x88A9
#define GL_MAX_PROGRAM_ATTRIBS_ARB              0x88AD
#define GL_MAX_PROGRAM_LOCAL_PARAMETERS_ARB     0x88B4
#define GL_MAX_PROGRAM_ENV_PARAMETERS_ARB       0x88B5
#define GL_PROGRAM_ERROR_POSITION_ARB           0x864B
#define GL_PROGRAM_ERROR_STRING_ARB             0x8874
#endif

/* ATI_fragment_shader (registry.khronos.org ATI_fragment_shader.txt) */
#ifndef GL_FRAGMENT_SHADER_ATI
#define GL_FRAGMENT_SHADER_ATI          0x8920
#define GL_REG_0_ATI                    0x8921
#define GL_REG_1_ATI                    0x8922
#define GL_REG_2_ATI                    0x8923
#define GL_REG_3_ATI                    0x8924
#define GL_REG_4_ATI                    0x8925
#define GL_REG_5_ATI                    0x8926
#define GL_CON_0_ATI                    0x8941
#define GL_CON_1_ATI                    0x8942
#define GL_CON_2_ATI                    0x8943
#define GL_CON_3_ATI                    0x8944
#define GL_CON_4_ATI                    0x8945
#define GL_CON_5_ATI                    0x8946
#define GL_CON_6_ATI                    0x8947
#define GL_CON_7_ATI                    0x8948
#define GL_MOV_ATI                      0x8961
#define GL_ADD_ATI                      0x8963
#define GL_MUL_ATI                      0x8964
#define GL_SUB_ATI                      0x8965
#define GL_DOT3_ATI                     0x8966
#define GL_DOT4_ATI                     0x8967
#define GL_MAD_ATI                      0x8968
#define GL_LERP_ATI                     0x8969
#define GL_CND_ATI                      0x896A
#define GL_CND0_ATI                     0x896B
#define GL_DOT2_ADD_ATI                 0x896C
#define GL_SECONDARY_INTERPOLATOR_ATI   0x896D
#define GL_SWIZZLE_STR_ATI              0x8976
#define GL_SWIZZLE_STQ_ATI              0x8977
#define GL_SWIZZLE_STR_DR_ATI           0x8978
#define GL_SWIZZLE_STQ_DQ_ATI           0x8979
#define GL_RED_BIT_ATI                  0x00000001
#define GL_GREEN_BIT_ATI                0x00000002
#define GL_BLUE_BIT_ATI                 0x00000004
#define GL_2X_BIT_ATI                   0x00000001
#define GL_4X_BIT_ATI                   0x00000002
#define GL_8X_BIT_ATI                   0x00000004
#define GL_HALF_BIT_ATI                 0x00000008
#define GL_QUARTER_BIT_ATI              0x00000010
#define GL_EIGHTH_BIT_ATI               0x00000020
#define GL_SATURATE_BIT_ATI             0x00000040
#define GL_COMP_BIT_ATI                 0x00000002
#define GL_NEGATE_BIT_ATI               0x00000004
#define GL_BIAS_BIT_ATI                 0x00000008
#endif

/* The extension's op calls, shaped as ATI_fragment_shader names them, on the
 * library's array form (dxsColorFragmentOpATI / dxsAlphaFragmentOpATI) */
#define dxsColorFragmentOp1ATI(op, dst, mask, mod, a1, r1, m1) \
    do { ULONG _dxa[3]; _dxa[0] = (a1); _dxa[1] = (r1); _dxa[2] = (m1); \
         dxsColorFragmentOpATI((op), (dst), (mask), (mod), 1, _dxa); } while (0)
#define dxsColorFragmentOp2ATI(op, dst, mask, mod, a1, r1, m1, a2, r2, m2) \
    do { ULONG _dxa[6]; _dxa[0] = (a1); _dxa[1] = (r1); _dxa[2] = (m1); \
         _dxa[3] = (a2); _dxa[4] = (r2); _dxa[5] = (m2); \
         dxsColorFragmentOpATI((op), (dst), (mask), (mod), 2, _dxa); } while (0)
#define dxsColorFragmentOp3ATI(op, dst, mask, mod, a1, r1, m1, a2, r2, m2, a3, r3, m3) \
    do { ULONG _dxa[9]; _dxa[0] = (a1); _dxa[1] = (r1); _dxa[2] = (m1); \
         _dxa[3] = (a2); _dxa[4] = (r2); _dxa[5] = (m2); \
         _dxa[6] = (a3); _dxa[7] = (r3); _dxa[8] = (m3); \
         dxsColorFragmentOpATI((op), (dst), (mask), (mod), 3, _dxa); } while (0)
#define dxsAlphaFragmentOp1ATI(op, dst, mod, a1, r1, m1) \
    do { ULONG _dxa[3]; _dxa[0] = (a1); _dxa[1] = (r1); _dxa[2] = (m1); \
         dxsAlphaFragmentOpATI((op), (dst), (mod), 1, _dxa); } while (0)
#define dxsAlphaFragmentOp2ATI(op, dst, mod, a1, r1, m1, a2, r2, m2) \
    do { ULONG _dxa[6]; _dxa[0] = (a1); _dxa[1] = (r1); _dxa[2] = (m1); \
         _dxa[3] = (a2); _dxa[4] = (r2); _dxa[5] = (m2); \
         dxsAlphaFragmentOpATI((op), (dst), (mod), 2, _dxa); } while (0)
#define dxsAlphaFragmentOp3ATI(op, dst, mod, a1, r1, m1, a2, r2, m2, a3, r3, m3) \
    do { ULONG _dxa[9]; _dxa[0] = (a1); _dxa[1] = (r1); _dxa[2] = (m1); \
         _dxa[3] = (a2); _dxa[4] = (r2); _dxa[5] = (m2); \
         _dxa[6] = (a3); _dxa[7] = (r3); _dxa[8] = (m3); \
         dxsAlphaFragmentOpATI((op), (dst), (mod), 3, _dxa); } while (0)

/* a program compiled by tools/vpcompile.py (an RVP blob) */
#ifndef GL_PROGRAM_FORMAT_RVP_RGL
#define GL_PROGRAM_FORMAT_RVP_RGL               0x52474c20
#endif

#define DX81SHADERS_NAME    "dx81shaders.library"
#define DX81SHADERS_VERSION 1

#endif /* DX81SHADERS_H */
