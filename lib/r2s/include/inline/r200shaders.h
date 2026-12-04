/* Automatically generated header (sfdc 1.11f)! Do not edit! */

#ifndef _INLINE_R200SHADERS_H
#define _INLINE_R200SHADERS_H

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

#ifndef R200SHADERS_BASE_NAME
#define R200SHADERS_BASE_NAME R200ShadersBase
#endif /* !R200SHADERS_BASE_NAME */

#define r2sGenProgramsARB(___n, ___programs) \
      LP2NR(0x1e, r2sGenProgramsARB , LONG, ___n, d0, ULONG *, ___programs, a0,\
      , R200SHADERS_BASE_NAME)

#define r2sDeleteProgramsARB(___n, ___programs) \
      LP2NR(0x24, r2sDeleteProgramsARB , LONG, ___n, d0, CONST ULONG *, ___programs, a0,\
      , R200SHADERS_BASE_NAME)

#define r2sBindProgramARB(___target, ___program) \
      LP2NR(0x2a, r2sBindProgramARB , ULONG, ___target, d0, ULONG, ___program, d1,\
      , R200SHADERS_BASE_NAME)

#define r2sProgramStringARB(___target, ___format, ___len, ___string) \
      LP4NR(0x30, r2sProgramStringARB , ULONG, ___target, d0, ULONG, ___format, d1, LONG, ___len, d2, CONST_APTR, ___string, a0,\
      , R200SHADERS_BASE_NAME)

#define r2sProgramEnvParameter4fvARB(___target, ___index, ___params) \
      LP3NR(0x36, r2sProgramEnvParameter4fvARB , ULONG, ___target, d0, ULONG, ___index, d1, CONST FLOAT *, ___params, a0,\
      , R200SHADERS_BASE_NAME)

#define r2sProgramLocalParameter4fvARB(___target, ___index, ___params) \
      LP3NR(0x3c, r2sProgramLocalParameter4fvARB , ULONG, ___target, d0, ULONG, ___index, d1, CONST FLOAT *, ___params, a0,\
      , R200SHADERS_BASE_NAME)

#define r2sEnable(___cap) \
      LP1NR(0x42, r2sEnable , ULONG, ___cap, d0,\
      , R200SHADERS_BASE_NAME)

#define r2sDisable(___cap) \
      LP1NR(0x48, r2sDisable , ULONG, ___cap, d0,\
      , R200SHADERS_BASE_NAME)

#define r2sIsProgramARB(___program) \
      LP1(0x4e, ULONG, r2sIsProgramARB , ULONG, ___program, d0,\
      , R200SHADERS_BASE_NAME)

#define r2sGetProgramivARB(___target, ___pname, ___params) \
      LP3NR(0x54, r2sGetProgramivARB , ULONG, ___target, d0, ULONG, ___pname, d1, LONG *, ___params, a0,\
      , R200SHADERS_BASE_NAME)

#define r2sGetProgramErrorStringARB() \
      LP0(0x5a, CONST_STRPTR, r2sGetProgramErrorStringARB ,\
      , R200SHADERS_BASE_NAME)

#define r2sGenFragmentShadersATI(___range) \
      LP1(0x60, ULONG, r2sGenFragmentShadersATI , ULONG, ___range, d0,\
      , R200SHADERS_BASE_NAME)

#define r2sBindFragmentShaderATI(___id) \
      LP1NR(0x66, r2sBindFragmentShaderATI , ULONG, ___id, d0,\
      , R200SHADERS_BASE_NAME)

#define r2sDeleteFragmentShaderATI(___id) \
      LP1NR(0x6c, r2sDeleteFragmentShaderATI , ULONG, ___id, d0,\
      , R200SHADERS_BASE_NAME)

#define r2sBeginFragmentShaderATI() \
      LP0NR(0x72, r2sBeginFragmentShaderATI ,\
      , R200SHADERS_BASE_NAME)

#define r2sEndFragmentShaderATI() \
      LP0NR(0x78, r2sEndFragmentShaderATI ,\
      , R200SHADERS_BASE_NAME)

#define r2sPassTexCoordATI(___dst, ___coord, ___swizzle) \
      LP3NR(0x7e, r2sPassTexCoordATI , ULONG, ___dst, d0, ULONG, ___coord, d1, ULONG, ___swizzle, d2,\
      , R200SHADERS_BASE_NAME)

#define r2sSampleMapATI(___dst, ___interp, ___swizzle) \
      LP3NR(0x84, r2sSampleMapATI , ULONG, ___dst, d0, ULONG, ___interp, d1, ULONG, ___swizzle, d2,\
      , R200SHADERS_BASE_NAME)

#define r2sColorFragmentOpATI(___op, ___dst, ___dstMask, ___dstMod, ___argc, ___args) \
      LP6NR(0x8a, r2sColorFragmentOpATI , ULONG, ___op, d0, ULONG, ___dst, d1, ULONG, ___dstMask, d2, ULONG, ___dstMod, d3, ULONG, ___argc, d4, CONST ULONG *, ___args, a0,\
      , R200SHADERS_BASE_NAME)

#define r2sAlphaFragmentOpATI(___op, ___dst, ___dstMod, ___argc, ___args) \
      LP5NR(0x90, r2sAlphaFragmentOpATI , ULONG, ___op, d0, ULONG, ___dst, d1, ULONG, ___dstMod, d2, ULONG, ___argc, d3, CONST ULONG *, ___args, a0,\
      , R200SHADERS_BASE_NAME)

#define r2sSetFragmentShaderConstantATI(___dst, ___value) \
      LP2NR(0x96, r2sSetFragmentShaderConstantATI , ULONG, ___dst, d0, CONST FLOAT *, ___value, a0,\
      , R200SHADERS_BASE_NAME)

#endif /* !_INLINE_R200SHADERS_H */
