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

#endif /* !_INLINE_DX81SHADERS_H */
