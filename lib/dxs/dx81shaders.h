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

/* a program compiled by tools/vpcompile.py (an RVP blob) */
#ifndef GL_PROGRAM_FORMAT_RVP_RGL
#define GL_PROGRAM_FORMAT_RVP_RGL               0x52474c20
#endif

#define DX81SHADERS_NAME    "dx81shaders.library"
#define DX81SHADERS_VERSION 1

#endif /* DX81SHADERS_H */
