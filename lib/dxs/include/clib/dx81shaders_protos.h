/* Automatically generated header (sfdc 1.11f)! Do not edit! */

#ifndef CLIB_DX81SHADERS_PROTOS_H
#define CLIB_DX81SHADERS_PROTOS_H

/*
**   $VER: dx81shaders_protos.h 1.0 (03.12.2026)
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


/* "dx81shaders.library" -- vertex programs on the R200 through RadeonGL */
/* (ARB_vertex_program's calls; programs compiled with tools/vpcompile.py) */
VOID dxsGenProgramsARB(LONG n, ULONG * programs);
VOID dxsDeleteProgramsARB(LONG n, CONST ULONG * programs);
VOID dxsBindProgramARB(ULONG target, ULONG program);
VOID dxsProgramStringARB(ULONG target, ULONG format, LONG len, CONST_APTR string);
VOID dxsProgramEnvParameter4fvARB(ULONG target, ULONG index, CONST FLOAT * params);
VOID dxsProgramLocalParameter4fvARB(ULONG target, ULONG index, CONST FLOAT * params);
VOID dxsEnable(ULONG cap);
VOID dxsDisable(ULONG cap);
ULONG dxsIsProgramARB(ULONG program);
VOID dxsGetProgramivARB(ULONG target, ULONG pname, LONG * params);
CONST_STRPTR dxsGetProgramErrorStringARB(void);

/* ATI_fragment_shader (2026-12-03); the ops take their arguments as an array */
/* of argc x (arg, rep, mod) -- dx81shaders.h has the ATI-shaped macros */
ULONG dxsGenFragmentShadersATI(ULONG range);
VOID dxsBindFragmentShaderATI(ULONG id);
VOID dxsDeleteFragmentShaderATI(ULONG id);
VOID dxsBeginFragmentShaderATI(void);
VOID dxsEndFragmentShaderATI(void);
VOID dxsPassTexCoordATI(ULONG dst, ULONG coord, ULONG swizzle);
VOID dxsSampleMapATI(ULONG dst, ULONG interp, ULONG swizzle);
VOID dxsColorFragmentOpATI(ULONG op, ULONG dst, ULONG dstMask, ULONG dstMod, ULONG argc, CONST ULONG * args);
VOID dxsAlphaFragmentOpATI(ULONG op, ULONG dst, ULONG dstMod, ULONG argc, CONST ULONG * args);
VOID dxsSetFragmentShaderConstantATI(ULONG dst, CONST FLOAT * value);

#ifdef __cplusplus
}
#endif /* __cplusplus */

#endif /* CLIB_DX81SHADERS_PROTOS_H */
