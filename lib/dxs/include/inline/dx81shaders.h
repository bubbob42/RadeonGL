/* Automatically generated header (sfdc 1.11f)! Do not edit! */

#ifndef _INLINE_DX81SHADERS_H
#define _INLINE_DX81SHADERS_H

#ifndef _SFDC_VARARG_DEFINED
#define _SFDC_VARARG_DEFINED
#ifdef __HAVE_IPTR_ATTR__
typedef APTR _sfdc_vararg __attribute__((iptr));
#else
typedef ULONG _sfdc_vararg;
#endif /* __HAVE_IPTR_ATTR__ */
#endif /* _SFDC_VARARG_DEFINED */

#ifndef __INLINE_MACROS_H
#include <inline/macros.h>
#endif /* !__INLINE_MACROS_H */

#ifndef DX81SHADERS_BASE_NAME
#define DX81SHADERS_BASE_NAME DX81ShadersBase
#endif /* !DX81SHADERS_BASE_NAME */

#define dxsGenProgramsARB(___n, ___programs) \
      LP2NR(0x1e, dxsGenProgramsARB , LONG, ___n, d0, ULONG *, ___programs, a0,\
      , DX81SHADERS_BASE_NAME)

#define dxsDeleteProgramsARB(___n, ___programs) \
      LP2NR(0x24, dxsDeleteProgramsARB , LONG, ___n, d0, CONST ULONG *, ___programs, a0,\
      , DX81SHADERS_BASE_NAME)

#define dxsBindProgramARB(___target, ___program) \
      LP2NR(0x2a, dxsBindProgramARB , ULONG, ___target, d0, ULONG, ___program, d1,\
      , DX81SHADERS_BASE_NAME)

#define dxsProgramStringARB(___target, ___format, ___len, ___string) \
      LP4NR(0x30, dxsProgramStringARB , ULONG, ___target, d0, ULONG, ___format, d1, LONG, ___len, d2, CONST_APTR, ___string, a0,\
      , DX81SHADERS_BASE_NAME)

#define dxsProgramEnvParameter4fvARB(___target, ___index, ___params) \
      LP3NR(0x36, dxsProgramEnvParameter4fvARB , ULONG, ___target, d0, ULONG, ___index, d1, CONST FLOAT *, ___params, a0,\
      , DX81SHADERS_BASE_NAME)

#define dxsProgramLocalParameter4fvARB(___target, ___index, ___params) \
      LP3NR(0x3c, dxsProgramLocalParameter4fvARB , ULONG, ___target, d0, ULONG, ___index, d1, CONST FLOAT *, ___params, a0,\
      , DX81SHADERS_BASE_NAME)

#define dxsEnable(___cap) \
      LP1NR(0x42, dxsEnable , ULONG, ___cap, d0,\
      , DX81SHADERS_BASE_NAME)

#define dxsDisable(___cap) \
      LP1NR(0x48, dxsDisable , ULONG, ___cap, d0,\
      , DX81SHADERS_BASE_NAME)

#define dxsIsProgramARB(___program) \
      LP1(0x4e, ULONG, dxsIsProgramARB , ULONG, ___program, d0,\
      , DX81SHADERS_BASE_NAME)

#define dxsGetProgramivARB(___target, ___pname, ___params) \
      LP3NR(0x54, dxsGetProgramivARB , ULONG, ___target, d0, ULONG, ___pname, d1, LONG *, ___params, a0,\
      , DX81SHADERS_BASE_NAME)

#define dxsGetProgramErrorStringARB() \
      LP0(0x5a, CONST_STRPTR, dxsGetProgramErrorStringARB ,\
      , DX81SHADERS_BASE_NAME)

#define dxsGenFragmentShadersATI(___range) \
      LP1(0x60, ULONG, dxsGenFragmentShadersATI , ULONG, ___range, d0,\
      , DX81SHADERS_BASE_NAME)

#define dxsBindFragmentShaderATI(___id) \
      LP1NR(0x66, dxsBindFragmentShaderATI , ULONG, ___id, d0,\
      , DX81SHADERS_BASE_NAME)

#define dxsDeleteFragmentShaderATI(___id) \
      LP1NR(0x6c, dxsDeleteFragmentShaderATI , ULONG, ___id, d0,\
      , DX81SHADERS_BASE_NAME)

#define dxsBeginFragmentShaderATI() \
      LP0NR(0x72, dxsBeginFragmentShaderATI ,\
      , DX81SHADERS_BASE_NAME)

#define dxsEndFragmentShaderATI() \
      LP0NR(0x78, dxsEndFragmentShaderATI ,\
      , DX81SHADERS_BASE_NAME)

#define dxsPassTexCoordATI(___dst, ___coord, ___swizzle) \
      LP3NR(0x7e, dxsPassTexCoordATI , ULONG, ___dst, d0, ULONG, ___coord, d1, ULONG, ___swizzle, d2,\
      , DX81SHADERS_BASE_NAME)

#define dxsSampleMapATI(___dst, ___interp, ___swizzle) \
      LP3NR(0x84, dxsSampleMapATI , ULONG, ___dst, d0, ULONG, ___interp, d1, ULONG, ___swizzle, d2,\
      , DX81SHADERS_BASE_NAME)

#define dxsColorFragmentOpATI(___op, ___dst, ___dstMask, ___dstMod, ___argc, ___args) \
      LP6NR(0x8a, dxsColorFragmentOpATI , ULONG, ___op, d0, ULONG, ___dst, d1, ULONG, ___dstMask, d2, ULONG, ___dstMod, d3, ULONG, ___argc, d4, CONST ULONG *, ___args, a0,\
      , DX81SHADERS_BASE_NAME)

#define dxsAlphaFragmentOpATI(___op, ___dst, ___dstMod, ___argc, ___args) \
      LP5NR(0x90, dxsAlphaFragmentOpATI , ULONG, ___op, d0, ULONG, ___dst, d1, ULONG, ___dstMod, d2, ULONG, ___argc, d3, CONST ULONG *, ___args, a0,\
      , DX81SHADERS_BASE_NAME)

#define dxsSetFragmentShaderConstantATI(___dst, ___value) \
      LP2NR(0x96, dxsSetFragmentShaderConstantATI , ULONG, ___dst, d0, CONST FLOAT *, ___value, a0,\
      , DX81SHADERS_BASE_NAME)

#endif /* !_INLINE_DX81SHADERS_H */
