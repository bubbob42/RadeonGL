/* Automatically generated header (sfdc 1.11f)! Do not edit! */

#ifndef CLIB_R200SHADERS_PROTOS_H
#define CLIB_R200SHADERS_PROTOS_H

/*
**   $VER: r200shaders_protos.h 1.0 (03.12.2026)
**
**   C prototypes. For use with 32 bit integers only.
**
**   Copyright (c) 2001 Amiga, Inc.
**       All Rights Reserved
*/

#include <exec/types.h>

#ifdef __cplusplus
extern "C" {
#endif /* __cplusplus */


/* "r200shaders.library" -- vertex programs and fragment shaders on the R200 */
/* through RadeonGL (ARB_vertex_program's calls, programs compiled with */
/* tools/vpcompile.py; ATI_fragment_shader's calls) */
VOID r2sGenProgramsARB(LONG n, ULONG * programs);
VOID r2sDeleteProgramsARB(LONG n, CONST ULONG * programs);
VOID r2sBindProgramARB(ULONG target, ULONG program);
VOID r2sProgramStringARB(ULONG target, ULONG format, LONG len, CONST_APTR string);
VOID r2sProgramEnvParameter4fvARB(ULONG target, ULONG index, CONST FLOAT * params);
VOID r2sProgramLocalParameter4fvARB(ULONG target, ULONG index, CONST FLOAT * params);
VOID r2sEnable(ULONG cap);
VOID r2sDisable(ULONG cap);
ULONG r2sIsProgramARB(ULONG program);
VOID r2sGetProgramivARB(ULONG target, ULONG pname, LONG * params);
CONST_STRPTR r2sGetProgramErrorStringARB(void);

/* ATI_fragment_shader (2026-12-03); the ops take their arguments as an array */
/* of argc x (arg, rep, mod) -- r200shaders.h has the ATI-shaped macros */
ULONG r2sGenFragmentShadersATI(ULONG range);
VOID r2sBindFragmentShaderATI(ULONG id);
VOID r2sDeleteFragmentShaderATI(ULONG id);
VOID r2sBeginFragmentShaderATI(void);
VOID r2sEndFragmentShaderATI(void);
VOID r2sPassTexCoordATI(ULONG dst, ULONG coord, ULONG swizzle);
VOID r2sSampleMapATI(ULONG dst, ULONG interp, ULONG swizzle);
VOID r2sColorFragmentOpATI(ULONG op, ULONG dst, ULONG dstMask, ULONG dstMod, ULONG argc, CONST ULONG * args);
VOID r2sAlphaFragmentOpATI(ULONG op, ULONG dst, ULONG dstMod, ULONG argc, CONST ULONG * args);
VOID r2sSetFragmentShaderConstantATI(ULONG dst, CONST FLOAT * value);

#ifdef __cplusplus
}
#endif /* __cplusplus */

#endif /* CLIB_R200SHADERS_PROTOS_H */
