/*
 * rglprog.h -- the PRIVATE interface between minigl.library (RadeonGL) and
 * r200shaders.library, its front for vertex programs and fragment shaders
 * (2026-12-03, branch r200shaders; docs/concept-shaders-2026-11.md, option
 * A2).
 *
 * Not for programs: a program opens r200shaders.library and calls its
 * vectors (include/proto/r200shaders.h). The front finds this table
 * through RadeonGL's public port (rglport.h, rp_Programs, version 3) and
 * takes it only when magic, version and size match exactly -- the two
 * libraries ship together, and the front refuses any other pairing.
 *
 * Every call acts on the CALLING task's current context (the task's own
 * dispatch table, lib/shell.c), as a GL call would; GL errors go where GL
 * puts them (glGetError). The semantics are ARB_vertex_program's.
 */

#ifndef RADEONGL_RGLPROG_H
#define RADEONGL_RGLPROG_H

#include <exec/types.h>

#define RGLPROG_MAGIC   0x52475031UL    /* 'RGP1' */
#define RGLPROG_VERSION 2       /* 2: ATI_fragment_shader */

/* ARB_vertex_program (registry.khronos.org ARB_vertex_program.txt) */
#define RGLP_VERTEX_PROGRAM_ARB                 0x8620UL
#define RGLP_PROGRAM_FORMAT_ASCII_ARB           0x8875UL
#define RGLP_PROGRAM_LENGTH_ARB                 0x8627UL
#define RGLP_PROGRAM_FORMAT_ARB                 0x8876UL
#define RGLP_PROGRAM_BINDING_ARB                0x8677UL
#define RGLP_PROGRAM_INSTRUCTIONS_ARB           0x88A0UL
#define RGLP_MAX_PROGRAM_INSTRUCTIONS_ARB       0x88A1UL
#define RGLP_MAX_PROGRAM_NATIVE_INSTRUCTIONS_ARB 0x88A3UL
#define RGLP_MAX_PROGRAM_TEMPORARIES_ARB        0x88A5UL
#define RGLP_MAX_PROGRAM_PARAMETERS_ARB         0x88A9UL
#define RGLP_MAX_PROGRAM_ATTRIBS_ARB            0x88ADUL
#define RGLP_MAX_PROGRAM_LOCAL_PARAMETERS_ARB   0x88B4UL
#define RGLP_MAX_PROGRAM_ENV_PARAMETERS_ARB     0x88B5UL
#define RGLP_PROGRAM_ERROR_POSITION_ARB         0x864BUL
#define RGLP_PROGRAM_NATIVE_INSTRUCTIONS_ARB    0x88A2UL
#define RGLP_PROGRAM_TEMPORARIES_ARB            0x88A4UL
#define RGLP_PROGRAM_NATIVE_TEMPORARIES_ARB     0x88A6UL
#define RGLP_MAX_PROGRAM_NATIVE_TEMPORARIES_ARB 0x88A7UL
#define RGLP_PROGRAM_PARAMETERS_ARB             0x88A8UL
#define RGLP_PROGRAM_NATIVE_PARAMETERS_ARB      0x88AAUL
#define RGLP_MAX_PROGRAM_NATIVE_PARAMETERS_ARB  0x88ABUL
#define RGLP_PROGRAM_ATTRIBS_ARB                0x88ACUL
#define RGLP_PROGRAM_NATIVE_ATTRIBS_ARB         0x88AEUL
#define RGLP_MAX_PROGRAM_NATIVE_ATTRIBS_ARB     0x88AFUL
#define RGLP_PROGRAM_ADDRESS_REGISTERS_ARB      0x88B0UL
#define RGLP_MAX_PROGRAM_ADDRESS_REGISTERS_ARB  0x88B1UL
#define RGLP_PROGRAM_NATIVE_ADDRESS_REGISTERS_ARB 0x88B2UL
#define RGLP_MAX_PROGRAM_NATIVE_ADDRESS_REGISTERS_ARB 0x88B3UL
#define RGLP_PROGRAM_UNDER_NATIVE_LIMITS_ARB    0x88B6UL
/* RadeonGL's own: a program compiled on the host (tools/vpcompile.py, the
 * RVP blob of src/r200/r2pvs.h) as glProgramStringARB's format */
#define RGLP_PROGRAM_FORMAT_RVP_RGL             0x52474c20UL
#define RGLP_FRAGMENT_SHADER_ATI                0x8920UL
#define RGLP_VERTEX_PROGRAM_POINT_SIZE_ARB      0x8642UL

struct RglProgIface
{
    ULONG magic;                    /* RGLPROG_MAGIC */
    UWORD version;                  /* RGLPROG_VERSION */
    UWORD size;                     /* sizeof (struct RglProgIface) */
    const char *id;                 /* minigl.library's $VER line */
    void (*GenPrograms)(LONG n, ULONG *ids);
    void (*DeletePrograms)(LONG n, const ULONG *ids);
    void (*BindProgram)(ULONG target, ULONG id);
    void (*ProgramString)(ULONG target, ULONG format, LONG len, const void *string);
    void (*ProgramEnvParameter)(ULONG target, ULONG index, const float *v);
    void (*ProgramLocalParameter)(ULONG target, ULONG index, const float *v);
    void (*EnableCap)(ULONG cap, ULONG on);     /* not "Enable": exec's macro */
    ULONG (*IsProgram)(ULONG id);
    void (*GetProgramiv)(ULONG target, ULONG pname, LONG *params);
    const char *(*ErrorString)(void);
    /* version 2 (2026-12-03): ATI_fragment_shader; the ops' arguments as
     * argc x (arg, rep, mod) */
    ULONG (*GenFragmentShaders)(ULONG range);
    void (*BindFragmentShader)(ULONG id);
    void (*DeleteFragmentShader)(ULONG id);
    void (*BeginFragmentShader)(void);
    void (*EndFragmentShader)(void);
    void (*PassTexCoord)(ULONG dst, ULONG coord, ULONG swizzle);
    void (*SampleMap)(ULONG dst, ULONG interp, ULONG swizzle);
    void (*ColorFragmentOp)(ULONG op, ULONG dst, ULONG mask, ULONG mod, ULONG argc, const ULONG *args);
    void (*AlphaFragmentOp)(ULONG op, ULONG dst, ULONG mod, ULONG argc, const ULONG *args);
    void (*SetFragmentShaderConstant)(ULONG dst, const float *v);
};

/* minigl.library's side (lib/rglprog.c) */
const struct RglProgIface *RglProg_IfaceBase(void);
const struct RglProgIface *RglProg_Iface(void);     /* rgl31.c: the same, asked once at the start */
void RglProg_Free(void *rgl);       /* the context goes (rgldlfix.c Rgldl_Free) */

#endif /* RADEONGL_RGLPROG_H */
