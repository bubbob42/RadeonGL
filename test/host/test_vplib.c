/*
 * test_vplib.c -- large vertex programs as a program meets them (2026-12-27):
 * the library's own lib/rglprog.c on the host, called through the interface
 * r200shaders.library calls (rglprog.h), over the core with src/core/vplarge.c.
 * The Amiga's headers come from test/host/libmock.h, as in test_fbolist.c.
 *
 *   limits   what the queries answer, before and after a load
 *   rows     program.local and program.env 0 to 191, the first one past them
 *   errors   refused and out of memory: GL's error, the string, the program
 *            in the object as it was
 *   memory   every byte back when names and contexts go
 *
 * What the programs draw is test_vplarge.c's.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "testkit.h"
#include <exec/memory.h>
#include <proto/exec.h>
#include <libraries/minigl_dispatch.h>
#include "rgl.h"
#include "rglint.h"
#include "rgltable.h"
#include "rglprog.h"
#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#include "vp_transform.h"
#include "vp_largerows.h"
#include "vp_vplmax.h"
#include "vp_vplcode.h"
#include "vp_vplhigh.h"

#define VP  RGLP_VERTEX_PROGRAM_ARB
#define RVP RGLP_PROGRAM_FORMAT_RVP_RGL

static struct Rgl rgl;
static struct R2Cs cs;
static ULONG stream[65536];
static ULONG *vram;
static const struct RglProgIface *gl;

/* --- what rglprog.c asks of the rest of the library ------------------------------- */

GLcontext Rgl_CurrentContext;
static LONG left = -1;                  /* allocations until one fails; -1: none does */
static LONG blocks;

APTR AllocVec(ULONG size, ULONG flags)
{
    (void) flags;
    if (left == 0)
        return NULL;
    if (left > 0)
        left--;
    blocks++;
    return calloc(1, size);
}

void FreeVec(APTR mem)
{
    if (mem != NULL)
        blocks--;
    free(mem);
}

void Forbid(void) { }
void Permit(void) { }
static MGLDispatchTable table;          /* the task's own: it may enable a program */
MGLDispatchTable *Shell_TaskTable(void) { return &table; }
void Rgltab_Arm(struct Core *c) { (void) c; }
static ULONG size_on = 2;               /* lib/rgl31.c's: the other cap, glEnable's too */
ULONG V31_ProgCap(struct Rgl *r, ULONG cap, ULONG on)
{
    (void) r;
    if (cap != RGLP_VERTEX_PROGRAM_POINT_SIZE_ARB)
        return GL_INVALID_ENUM;
    size_on = on;
    return 0;
}
const char *Back_IdString(void) { return "test"; }
LONG GetVar(STRPTR name, STRPTR to, LONG size, LONG flags)
{
    (void) name; (void) to; (void) size; (void) flags;
    return -1;
}

static APTR EnvAlloc(APTR env, ULONG size) { (void) env; return AllocVec(size, MEMF_ANY | MEMF_CLEAR); }
static void EnvFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; FreeVec(mem); }
static LONG EnvIdle(APTR env) { (void) env; return 0; }

/* --- helpers ----------------------------------------------------------------------- */

static LONG Get(ULONG name)
{
    LONG v;

    v = -77;
    gl->GetProgramiv(VP, name, &v);
    return v;
}

static void Err(ULONG want_)
{
    CHECK_HEX(Core_GetError(&rgl.core), want_);
    rgl.err_where = NULL;
}

static void Context(void)
{
    struct CoreTarget t;
    struct CoreEnv e;

    memset(&rgl, 0, sizeof(rgl));
    memset(&t, 0, sizeof(t));
    R2Cs_InitBuffer(&cs, stream, sizeof(stream) / 4, 1);
    t.width = t.color_pitch = t.depth_pitch = 64;
    t.height = 64;
    t.color_gpu = 0x10000UL;
    t.depth_gpu = 0x20000UL;
    t.color_format = R_COLOR_FORMAT_RGB565;
    e.alloc = EnvAlloc;
    e.alloc_raw = NULL;
    e.free = EnvFree;
    e.wait_idle = EnvIdle;
    e.env = NULL;
    CHECK_INT(Core_Init(&rgl.core, &cs, &e, &t, 0x40000UL, vram, 0x40000UL), GL_NO_ERROR);
    Rgl_CurrentContext = (GLcontext) &rgl;
    table.currentContext = &Rgl_CurrentContext;
}

/* what is left of a context when its programs are gone */
static void Away(void)
{
    RglProg_Free(&rgl);
    Core_Free(&rgl.core);
    CHECK_INT(blocks, 0);
}

static void Load(ULONG id, const void *blob, ULONG size)
{
    gl->BindProgram(VP, id);
    gl->ProgramString(VP, RVP, (LONG) size, blob);
}

/* --- the tests ---------------------------------------------------------------------- */

static void Limits(void)
{
    CHECK_INT(Get(RGLP_MAX_PROGRAM_INSTRUCTIONS_ARB), 128);
    CHECK_INT(Get(RGLP_MAX_PROGRAM_NATIVE_INSTRUCTIONS_ARB), 128);
    CHECK_INT(Get(RGLP_MAX_PROGRAM_PARAMETERS_ARB), 192);
    CHECK_INT(Get(RGLP_MAX_PROGRAM_NATIVE_PARAMETERS_ARB), 192);
    CHECK_INT(Get(RGLP_MAX_PROGRAM_LOCAL_PARAMETERS_ARB), 192);
    CHECK_INT(Get(RGLP_MAX_PROGRAM_ENV_PARAMETERS_ARB), 192);
    CHECK_INT(Get(RGLP_MAX_PROGRAM_TEMPORARIES_ARB), 12);
    CHECK_INT(Get(RGLP_MAX_PROGRAM_NATIVE_ADDRESS_REGISTERS_ARB), 1);
    Err(GL_NO_ERROR);
}

static void test_limits(void)
{
    static const struct { const void *blob; ULONG size; LONG instr, params, addr; } p[] = {
        { vp_transform, sizeof(vp_transform), 6, 4, 0 },
        { vp_vplmax, sizeof(vp_vplmax), 128, 192, 1 },
        { vp_vplhigh, sizeof(vp_vplhigh), 12, 11, 0 },
        { vp_vplcode, sizeof(vp_vplcode), 128, 6, 0 },
        { vp_largerows, sizeof(vp_largerows), 11, 192, 1 },
        { vp_transform, sizeof(vp_transform), 6, 4, 0 }
    };
    ULONG id[2], i, k;

    Context();
    Limits();
    gl->GenPrograms(2, id);
    for (i = 0; i < 6; i++)
        for (k = 0; k < 2; k++)             /* a name of its own, one that changes */
        {
            if (k == 0)
                gl->GenPrograms(1, id);
            Load(id[k], p[i].blob, p[i].size);
            Err(GL_NO_ERROR);
            CHECK_INT(Get(RGLP_PROGRAM_INSTRUCTIONS_ARB), p[i].instr);
            CHECK_INT(Get(RGLP_PROGRAM_NATIVE_INSTRUCTIONS_ARB), p[i].instr);
            CHECK_INT(Get(RGLP_PROGRAM_PARAMETERS_ARB), p[i].params);
            CHECK_INT(Get(RGLP_PROGRAM_NATIVE_PARAMETERS_ARB), p[i].params);
            CHECK_INT(Get(RGLP_PROGRAM_ADDRESS_REGISTERS_ARB), p[i].addr);
            CHECK_INT(Get(RGLP_PROGRAM_UNDER_NATIVE_LIMITS_ARB), 1);
            CHECK_INT(Get(RGLP_PROGRAM_ERROR_POSITION_ARB), -1);
            CHECK_INT(strlen(gl->ErrorString()), 0);
        }
    Limits();
    gl->EnableCap(VP, 1);
    Err(GL_NO_ERROR);
    CHECK_INT(VProg_Active(&rgl.core), 1);
    gl->EnableCap(VP, 0);
    Away();
}

static void test_rows(void)
{
    float v[4];
    ULONG id, i;
    struct CoreVProg *p;

    Context();
    gl->GenPrograms(1, &id);
    v[1] = v[2] = v[3] = 0.0f;
    gl->ProgramLocalParameter(VP, 0, v);
    Err(GL_INVALID_OPERATION);              /* none bound */
    gl->ProgramLocalParameter(VP, 100, v);
    Err(GL_INVALID_OPERATION);
    gl->ProgramEnvParameter(VP, 191, v);    /* needs none */
    Err(GL_NO_ERROR);
    Load(id, vp_vplhigh, sizeof(vp_vplhigh));
    for (i = 0; i < 192; i++)
    {
        v[0] = (float) i;
        gl->ProgramLocalParameter(VP, i, v);
        v[0] = (float) (1000 + i);
        gl->ProgramEnvParameter(VP, i, v);
    }
    Err(GL_NO_ERROR);
    p = rgl.core.vp->prog;
    for (i = 0; i < 96; i++)
        CHECK(p->local[i][0] == (float) i && p->local2[i][0] == (float) (96 + i)
              && rgl.core.vp->env[i][0] == (float) (1000 + i)
              && rgl.core.vp->env2[i][0] == (float) (1096 + i));
    for (i = 192; i != 0; i = (i == 192) ? 0x80000000UL : (i == 0x80000000UL) ? 0xffffffffUL : 0)
    {
        gl->ProgramLocalParameter(VP, i, v);
        Err(GL_INVALID_VALUE);
        gl->ProgramEnvParameter(VP, i, v);
        Err(GL_INVALID_VALUE);
    }
    gl->ProgramLocalParameter(VP, 1, NULL);
    Err(GL_INVALID_VALUE);
    gl->ProgramEnvParameter(VP, 1, NULL);
    Err(GL_INVALID_VALUE);
    gl->ProgramLocalParameter(VP + 1, 100, v);
    Err(GL_INVALID_ENUM);
    Away();
    /* no memory for the rows from 96 on */
    Context();
    gl->GenPrograms(1, &id);
    Load(id, vp_transform, sizeof(vp_transform));
    left = 0;
    gl->ProgramLocalParameter(VP, 96, v);
    Err(GL_OUT_OF_MEMORY);
    gl->ProgramEnvParameter(VP, 96, v);
    Err(GL_OUT_OF_MEMORY);
    gl->ProgramLocalParameter(VP, 95, v);
    gl->ProgramEnvParameter(VP, 95, v);
    Err(GL_NO_ERROR);
    left = -1;
    Away();
    /* and none for the context's part */
    Context();
    left = 0;
    gl->ProgramEnvParameter(VP, 5, v);
    Err(GL_OUT_OF_MEMORY);
    gl->ProgramEnvParameter(VP, 105, v);
    Err(GL_OUT_OF_MEMORY);
    left = -1;
    Away();
}

static void test_errors(void)
{
    static unsigned char bad[sizeof(vp_vplmax)];
    ULONG id, step;

    Context();
    gl->GenPrograms(1, &id);
    Load(id, vp_transform, sizeof(vp_transform));
    Err(GL_NO_ERROR);
    for (step = 0; step < 2; step++)
    {
        left = (LONG) step;
        gl->ProgramString(VP, RVP, sizeof(vp_vplmax), vp_vplmax);
        left = -1;
        Err(GL_OUT_OF_MEMORY);
        CHECK(strstr(gl->ErrorString(), "memory") != NULL);
        CHECK_INT(Get(RGLP_PROGRAM_ERROR_POSITION_ARB), 0);
        CHECK_INT(Get(RGLP_PROGRAM_INSTRUCTIONS_ARB), 6);
        CHECK_INT(Get(RGLP_PROGRAM_UNDER_NATIVE_LIMITS_ARB), 1);
    }
    memcpy(bad, vp_vplmax, sizeof(bad));
    bad[9] = 129;                               /* the instructions' low byte */
    gl->ProgramString(VP, RVP, sizeof(bad), bad);
    Err(GL_INVALID_OPERATION);
    CHECK(strstr(gl->ErrorString(), "128") != NULL);
    CHECK_INT(Get(RGLP_PROGRAM_INSTRUCTIONS_ARB), 6);
    gl->ProgramString(VP, RVP, sizeof(vp_vplmax) - 4, vp_vplmax);
    Err(GL_INVALID_OPERATION);
    gl->ProgramString(VP, RVP, sizeof(vp_vplmax), NULL);
    Err(GL_INVALID_OPERATION);
    CHECK_INT(Get(RGLP_PROGRAM_INSTRUCTIONS_ARB), 6);
    gl->ProgramString(VP, RVP, sizeof(vp_vplmax), vp_vplmax);
    Err(GL_NO_ERROR);
    CHECK_INT(strlen(gl->ErrorString()), 0);
    gl->ProgramString(VP, RVP, sizeof(vp_transform) - 4, vp_transform);
    Err(GL_INVALID_OPERATION);
    CHECK_INT(Get(RGLP_PROGRAM_INSTRUCTIONS_ARB), 128);     /* the large one stays */
    Away();
}

static void test_memory(void)
{
    ULONG id[8], i, k;
    float v[4];
    LONG small;

    v[0] = v[1] = v[2] = v[3] = 1.0f;
    Context();
    gl->GenPrograms(8, id);
    for (i = 0; i < 8; i++)
        Load(id[i], vp_transform, sizeof(vp_transform));
    gl->EnableCap(VP, 1);
    small = blocks;
    for (k = 0; k < 3; k++)
    {
        for (i = 0; i < 8; i++)
        {
            Load(id[i], vp_vplmax, sizeof(vp_vplmax));
            if (k == 2)
                gl->ProgramLocalParameter(VP, 150, v);
        }
        CHECK_INT(blocks, small + 1 + 8 + (k == 2 ? 8 : 0));    /* the context's part, one each, the rows */
        for (i = 0; i < 8; i++)
            Load(id[i], vp_transform, sizeof(vp_transform));
        CHECK_INT(blocks, small + 1 + (k == 2 ? 8 : 0));
    }
    Load(id[3], vp_vplmax, sizeof(vp_vplmax));
    gl->DeletePrograms(1, &id[3]);              /* the bound one, enabled */
    Err(GL_NO_ERROR);
    CHECK_INT(blocks, small + 1 + 7 - 1);
    CHECK(rgl.core.vp->prog == NULL);
    Load(id[4], vp_vplmax, sizeof(vp_vplmax));
    Away();                                     /* the rest with the context */
}

/* r2sEnable of the caps that are not rglprog.c's own, and glDeletePrograms'
 * list: 0, a name never made, one twice, the bound one */
static void test_caps_delete(void)
{
    ULONG id[4], del[6];
    ULONG i;

    Context();
    gl->EnableCap(RGLP_VERTEX_PROGRAM_POINT_SIZE_ARB, 1);
    Err(GL_NO_ERROR);
    CHECK_INT(size_on, 1);
    gl->EnableCap(RGLP_VERTEX_PROGRAM_POINT_SIZE_ARB, 0);
    Err(GL_NO_ERROR);
    CHECK_INT(size_on, 0);
    gl->EnableCap(GL_BLEND, 1);
    Err(GL_INVALID_ENUM);
    gl->EnableCap(GL_BLEND, 0);
    Err(GL_INVALID_ENUM);
    gl->GenPrograms(-1, id);
    Err(GL_INVALID_VALUE);
    gl->DeletePrograms(-1, id);
    Err(GL_INVALID_VALUE);
    gl->GenPrograms(4, id);
    for (i = 0; i < 4; i++)
        Load(id[i], vp_transform, sizeof(vp_transform));
    CHECK(rgl.core.vp->prog != NULL);
    del[0] = 0;
    del[1] = 9999;
    del[2] = id[1];
    del[3] = id[1];
    del[4] = id[3];                             /* the bound one, the table's last */
    del[5] = id[2];
    gl->DeletePrograms(5, del);
    Err(GL_NO_ERROR);
    CHECK(rgl.core.vp->prog == NULL);
    CHECK_INT(gl->IsProgram(id[0]), 1);
    CHECK_INT(gl->IsProgram(id[1]), 0);
    CHECK_INT(gl->IsProgram(id[2]), 1);
    CHECK_INT(gl->IsProgram(id[3]), 0);
    gl->BindProgram(VP, id[2]);
    CHECK(rgl.core.vp->prog != NULL);
    gl->DeletePrograms(0, NULL);
    gl->DeletePrograms(1, del + 5);
    Err(GL_NO_ERROR);
    CHECK(rgl.core.vp->prog == NULL);
    CHECK_INT(gl->IsProgram(id[0]), 1);
    Away();
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    vram = (ULONG *) calloc(1, 0x40000UL);
    gl = RglProg_IfaceBase();
    test_limits();
    test_rows();
    test_errors();
    test_memory();
    test_caps_delete();
    return tk_done("test_vplib");
}
