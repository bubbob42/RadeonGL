/*
 * fshader.h -- ATI_fragment_shader on the R200 (r200shaders phase 4,
 * docs/concept-shaders-2026-11.md; the register contract is
 * src/r200/r2afs.h). Pure C89, no allocation, no OS calls: the caller
 * owns every struct.
 *
 * Two halves, as in Mesa amber:
 *  - the API (main/atifragshader.c): FShader_Begin .. FShader_End record
 *    a shader in a struct CoreFShader with Mesa's state machine. Every
 *    call returns the GL error Mesa raises at that point (0 = none) for
 *    the library's glGetError; a call that fails records nothing.
 *  - the compiler (r200_fragshader.c): FShader_Compile turns a finished
 *    shader into the R200 register image, struct R2AfsImage -- what
 *    r200UpdateFSArith, r200UpdateFSRouting and r200UpdateFSConstants
 *    would leave in those registers, for 2D textures.
 *
 * What stays the library's (Mesa's object management, not here):
 *  - glGenFragmentShadersATI / glBindFragmentShaderATI /
 *    glDeleteFragmentShaderATI: the names, and GL_INVALID_OPERATION while
 *    the current shader is being defined (FShader_Compiling, Mesa
 *    atifragshader.c lines 200, 224, 277), GL_INVALID_VALUE for a range of
 *    0 (line 195). glBeginFragmentShaderATI works on the bound shader
 *    (name 0 included); while it is open the binding cannot change, so
 *    Mesa's context-wide "Compiling" is the bound shader's compiling flag.
 *  - glSetFragmentShaderConstantATI: FShader_SetConstant while the bound
 *    shader is being defined, FShader_SetGlobalConstant otherwise (line
 *    812); both check <dst> first (line 805).
 *  - the texture units: GL_MAX_TEXTURE_UNITS is the R200's 6
 *    (R2AFS_UNITS), so GL_TEXTURE6/7_ARB are GL_INVALID_ENUM here.
 */

#ifndef CORE_FSHADER_H
#define CORE_FSHADER_H

#include <exec/types.h>
#include "r2afs.h"

/* Setup instruction kinds (Mesa ATI_FRAGMENT_SHADER_PASS_OP / SAMPLE_OP) */
#define FS_SETUP_PASS       2
#define FS_SETUP_SAMPLE     3

/* An instruction half (Mesa ATI_FRAGMENT_SHADER_COLOR_OP / ALPHA_OP) */
#define FS_COLOR            0
#define FS_ALPHA            1

/* Mesa's write masks (WRITEMASK_*) as a colour op's dstMask is recorded:
 * GL_RED_BIT_ATI 1, GREEN 2, BLUE 4; GL_NONE becomes FS_MASK_RGB; an
 * alpha op always writes FS_MASK_A (atifragshader.c lines 725-730) */
#define FS_MASK_RGB         7UL
#define FS_MASK_A           8UL

/* One source argument, as glColorFragmentOpNATI passes argN, argNRep,
 * argNMod (Mesa atifragshader_src_register) */
struct CoreFSArg
{
    ULONG index;    /* GL_REG_n_ATI, GL_CON_n_ATI, GL_ZERO, GL_ONE,
                     * GL_PRIMARY_COLOR_ARB, GL_SECONDARY_INTERPOLATOR_ATI */
    ULONG rep;      /* GL_NONE, GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA */
    ULONG mod;      /* GL_2X_BIT_ATI | GL_COMP_BIT_ATI | GL_NEGATE_BIT_ATI | GL_BIAS_BIT_ATI */
};

/* One instruction slot: [FS_COLOR] and [FS_ALPHA] run side by side
 * (Mesa atifs_instruction) */
struct CoreFSInst
{
    ULONG op[2];                /* GL_MOV_ATI ..; 0 = that half is empty */
    ULONG argc[2];              /* 1..3, as the entry point (Op1/2/3) */
    struct CoreFSArg arg[2][3];
    ULONG dst[2];               /* GL_REG_n_ATI; 0 = that half writes nothing */
    ULONG dstmod[2];            /* GL_2X_BIT_ATI .. | GL_SATURATE_BIT_ATI */
    ULONG dstmask[2];           /* FS_MASK_*: colour 1..7, alpha FS_MASK_A */
};

/* glPassTexCoordATI / glSampleMapATI for one register in one pass (Mesa
 * atifs_setupinst): register n is texture unit n */
struct CoreFSSetup
{
    ULONG op;                   /* FS_SETUP_PASS, FS_SETUP_SAMPLE; 0 = none */
    ULONG src;                  /* GL_TEXTUREn_ARB, or GL_REG_n_ATI (second pass) */
    ULONG swizzle;              /* GL_SWIZZLE_STR_ATI .. GL_SWIZZLE_STQ_DQ_ATI */
};

/* A shader object (Mesa ati_fragment_shader). FShader_Init before first
 * use; the library keeps one per shader name. */
struct CoreFShader
{
    struct CoreFSInst inst[R2AFS_PASSES][R2AFS_INST];
    struct CoreFSSetup setup[R2AFS_PASSES][R2AFS_REGS];
    float consts[R2AFS_CONSTS][4];  /* local constants (Constants) */
    ULONG localconst;           /* bit n: CON_n set inside Begin/End (LocalConstDef) */
    ULONG ninst[R2AFS_PASSES];  /* instruction slots per pass (numArithInstr) */
    ULONG regs[R2AFS_PASSES];   /* bit n: REG_n has a setup instruction (regsAssigned) */
    ULONG npasses;              /* 1 or 2 after End (NumPasses) */
    ULONG curpass;              /* 0 setup 1, 1 arith 1, 2 setup 2, 3 arith 2 (cur_pass) */
    ULONG lastop;               /* FS_COLOR / FS_ALPHA (last_optype) */
    ULONG interp1;              /* PRIMARY/SECONDARY read in pass 1 (interpinp1) */
    ULONG swizzlerq;            /* 2 bits per coordinate set: 1 STR, 2 STQ (swizzlerq) */
    ULONG defined;              /* Begin was called once (Mesa: Instructions[0] != NULL) */
    ULONG compiling;            /* between Begin and End */
    ULONG valid;                /* End was called (isValid -- set even when End reports an error) */
    ULONG enderr;               /* the error End reported, 0 = none */
};

/* --- the API ------------------------------------------------------------ */

/* A fresh object: not defined yet (Mesa _mesa_new_ati_fragment_shader) */
void  FShader_Init(struct CoreFShader *s);

/* TRUE between Begin and End -- the library's test for Gen/Bind/Delete
 * and for which constant FShader_Set*Constant sets */
ULONG FShader_Compiling(const struct CoreFShader *s);

/* glBeginFragmentShaderATI: forgets the old definition.
 * GL_INVALID_OPERATION: already inside Begin/End (line 314). */
ULONG FShader_Begin(struct CoreFShader *s);

/* glEndFragmentShaderATI. Closes the definition even when it reports an
 * error (the spec's "side effect"), as Mesa does.
 * GL_INVALID_OPERATION: outside Begin/End (line 369, nothing changes);
 * PRIMARY_COLOR or SECONDARY_INTERPOLATOR read in the first pass of a
 * two-pass shader (line 373); a pass without arithmetic (line 381). */
ULONG FShader_End(struct CoreFShader *s);

/* glPassTexCoordATI(dst, coord, swizzle) / glSampleMapATI(dst, interp,
 * swizzle). Errors (lines PassTexCoord / SampleMap):
 *  GL_INVALID_OPERATION outside Begin/End (441/514); a third pass, or
 *    dst already set up in this pass (448/521); coord a register in the
 *    first pass (464/538); a register with SWIZZLE_STQ(_DQ) (472/546); a
 *    coordinate set used with STR-type and STQ-type swizzles (478/552 --
 *    over the whole shader, as Mesa: RE_CNTL holds one choice per set);
 *  GL_INVALID_ENUM dst not REG_0..5 (453/526); coord not REG_0..5 or
 *    TEXTURE0..5 (458/531); swizzle not STR..STQ_DQ (468/542; Mesa's
 *    test there is mis-bracketed and lets values above STQ_DQ through,
 *    see fshader.c). */
ULONG FShader_PassTexCoord(struct CoreFShader *s, ULONG dst, ULONG coord, ULONG swizzle);
ULONG FShader_SampleMap(struct CoreFShader *s, ULONG dst, ULONG interp, ULONG swizzle);

/* glColorFragmentOp{1,2,3}ATI(op, dst, dstMask, dstMod, args...):
 * argc = 1..3 (the entry point), args[0..argc-1]. Errors, in Mesa's order
 * (_mesa_FragmentOpXATI):
 *  GL_INVALID_VALUE argc not 1..3 or args NULL (not reachable from GL);
 *  GL_INVALID_OPERATION outside Begin/End (595); a ninth slot in the
 *    pass (614);
 *  GL_INVALID_ENUM dst not REG_0..5 (624); dstMod with two scale bits or
 *    an unknown bit (628); op not MOV, ADD..DOT2_ADD (636);
 *  GL_INVALID_OPERATION DOT4 with SECONDARY_INTERPOLATOR rep ALPHA/NONE
 *    (655);
 *  per argument (check_arith_arg): GL_INVALID_ENUM not a constant,
 *    register, ZERO, ONE, PRIMARY_COLOR or SECONDARY_INTERPOLATOR (153);
 *    GL_INVALID_OPERATION SECONDARY_INTERPOLATOR with rep ALPHA (168);
 *  GL_INVALID_OPERATION three different constants (674).
 * Not checked, as in Mesa: dstMask (bits above BLUE are ignored at
 * compile), argNRep values (unknown = NONE), argNMod bits, the argument
 * count against the op (a missing argument reads as GL_ZERO). As in
 * Mesa, a second or third argument of GL_ZERO is not recorded (line 701,
 * "if (arg2)"): its rep and mod are dropped. */
ULONG FShader_ColorOp(struct CoreFShader *s, ULONG op, ULONG dst, ULONG dstMask, ULONG dstMod,
                      ULONG argc, const struct CoreFSArg *args);

/* glAlphaFragmentOp{1,2,3}ATI: as FShader_ColorOp, writes alpha only. It
 * shares the slot of the colour op just before it in the pass; else it
 * opens a slot of its own. Further errors:
 *  GL_INVALID_OPERATION DOT3/DOT4/DOT2_ADD without the same colour op in
 *    its slot, or not DOT4 after a colour DOT4 (641);
 *    SECONDARY_INTERPOLATOR with rep ALPHA or NONE (171). */
ULONG FShader_AlphaOp(struct CoreFShader *s, ULONG op, ULONG dst, ULONG dstMod,
                      ULONG argc, const struct CoreFSArg *args);

/* glSetFragmentShaderConstantATI inside Begin/End: the shader's local
 * constant, which overrides the global one while the shader is bound.
 * GL_INVALID_ENUM dst not CON_0..7 (805); GL_INVALID_OPERATION when s is
 * not being defined -- not a GL error: the library calls
 * FShader_SetGlobalConstant then (line 817). */
ULONG FShader_SetConstant(struct CoreFShader *s, ULONG dst, const float *rgba);

/* glSetFragmentShaderConstantATI outside Begin/End: global[] is the
 * context's 8 x 4 floats (constant n at global[4 * n ..]), the caller's.
 * GL_INVALID_ENUM dst not CON_0..7 (805). */
ULONG FShader_SetGlobalConstant(float *global, ULONG dst, const float *rgba);

/* --- the compiler ----------------------------------------------------------- */

/* The register image of a defined shader (see struct R2AfsImage):
 *  global          the context's global constants, 8 x 4 floats as for
 *                  FShader_SetGlobalConstant (NULL: all 0, Mesa's initial)
 *  tex2d_bound     bit n: a complete texture is bound and enabled on unit
 *                  n (Mesa's ctx->Texture.Unit[n]._Current != NULL)
 *  cube_bound      bit n: ... and it is a cube map (its samples read cube
 *                  coordinates, CUBIC_ENV); the rest are 2D
 * Returns 0, or GL_INVALID_OPERATION (out zeroed) when the shader was
 * never defined or is still being defined. A shader whose End reported
 * an error compiles as Mesa would draw it (s->enderr says so). */
ULONG FShader_Compile(const struct CoreFShader *s, const float *global, ULONG tex2d_bound,
                      ULONG cube_bound, struct R2AfsImage *out);

#endif /* CORE_FSHADER_H */
