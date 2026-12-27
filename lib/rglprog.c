/*
 * rglprog.c -- vertex-program objects and the private interface that
 * r200shaders.library calls (rglprog.h; 2026-12-03, branch r200shaders).
 *
 * Program objects belong to a context (MiniGL has no shared lists). Their
 * names and storage live here, in a small table per context; the program
 * itself (code, bindings, program.local) is a struct CoreVProg, sent to
 * the card by src/core/vprog.c. A name becomes an object when it is first
 * bound, as ARB_vertex_program says; binding 0 means no program.
 *
 * Every call acts on the calling task's current context (its own dispatch
 * table, lib/shell.c) and reports errors through GL's error (glGetError).
 * A task on the shared table (more than 32 tasks) cannot enable a program:
 * the draw hooks that send it live in the task's own table (rgltable.c).
 * Linked last (Makefile LIB_LAST): nothing GLQuake runs moves.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <libraries/minigl_dispatch.h>

#include "backend.h"
#include "rgl.h"
#include "rglint.h"
#include "rgltable.h"
#include "rglprog.h"
#include "core.h"
#include "coreint.h"
#include "glconst.h"
#include "fshader.h"                /* ATI_fragment_shader: the shader objects */

#define TABLES 16                   /* contexts with programs at once */

struct ProgName
{
    ULONG id;
    struct CoreVProg *p;            /* NULL: generated, not yet bound */
};

struct FsName
{
    ULONG id;
    struct CoreFShader *f;          /* NULL: generated, not yet bound */
};

struct ProgTable
{
    struct Rgl *ctx;                /* NULL: a free entry */
    struct ProgName *names;
    ULONG n, cap;
    ULONG next_id;
    ULONG bound;                    /* the name bound to GL_VERTEX_PROGRAM_ARB */
    LONG err_pos;                   /* GL_PROGRAM_ERROR_POSITION_ARB */
    char err[100];                  /* GL_PROGRAM_ERROR_STRING_ARB */
    /* ATI_fragment_shader (2026-12-03): its own names (glGenFragmentShadersATI) */
    struct FsName *fs;
    ULONG fs_n, fs_cap;
    ULONG fs_next;
    ULONG fs_bound;                 /* the name bound, 0 = the default shader */
    struct CoreFShader *fs_default; /* name 0's (made at its first Begin), or NULL */
};

static struct ProgTable tables[TABLES];

/* --- small things ------------------------------------------------------------ */

static void SetError(struct Core *c, ULONG e, const char *where)
{
    if (c->error == 0)
    {
        c->error = e;
        if (((struct Rgl *) c)->err_where == NULL)
            ((struct Rgl *) c)->err_where = where;
    }
}

static ULONG Bits(ULONG v)
{
    ULONG n;

    for (n = 0; v != 0; v &= v - 1)
        n++;
    return n;
}

static void CopyStr(char *d, const char *s, ULONG n)
{
    ULONG i;

    for (i = 0; s != NULL && s[i] != 0 && i < n - 1; i++)
        d[i] = s[i];
    d[i] = 0;
}

/* The calling task's current context, or NULL; a task without a table of
 * its own (the shared one, or a subtask drawing through its parent's)
 * reaches the library's current context, as rgldlfix.c does -- before, its
 * every call was dropped without an error (audit lib-8) */
static struct Rgl *Ctx(void)
{
    MGLDispatchTable *t;

    t = Shell_TaskTable();
    if (t != NULL && t->currentContext != NULL)
        return (struct Rgl *) *t->currentContext;
    if (t == NULL)
        return (struct Rgl *) Rgl_CurrentContext;
    return NULL;
}

/* Ctx() for a call that is an error between glBegin and glEnd -- every
 * one here but the error string (ARB_vertex_program, ATI_fragment_shader;
 * audit lib-3, vcore-9: they changed the vertex layout under the open
 * packet). NULL: no context, or the error raised. */
static struct Rgl *CtxOut(const char *where)
{
    struct Rgl *r;

    if ((r = Ctx()) == NULL)
        return NULL;
    if (IN_BEGIN(&r->core))
    {
        SetError(&r->core, GL_INVALID_OPERATION, where);
        return NULL;
    }
    return r;
}

/* RadeonGLVProgBank0=1: programs where Mesa puts them (vprog.c), read once
 * before the first program is loaded (the load moves its parameters) */
static void ReadEnv(void)
{
    static ULONG done = 0;
    char v[4];

    if (done)
        return;
    done = 1;
    if (GetVar((STRPTR) "RadeonGLVProgBank0", (STRPTR) v, sizeof(v), 0) > 0 && v[0] == '1')
        VProg_Bank0 = 1;
}

/* The context's table; made when make is set */
static struct ProgTable *Table(struct Rgl *r, BOOL make)
{
    struct ProgTable *t;
    struct ProgTable *free_t;
    ULONG i;

    if (make)
        ReadEnv();                  /* never from RglProg_Free: LibClose, no file I/O there (lib-9) */
    t = NULL;
    free_t = NULL;
    Forbid();
    for (i = 0; i < TABLES; i++)
    {
        if (tables[i].ctx == r)
        {
            t = &tables[i];
            break;
        }
        if (tables[i].ctx == NULL && free_t == NULL)
            free_t = &tables[i];
    }
    if (t == NULL && make && free_t != NULL)
    {
        free_t->ctx = r;
        free_t->names = NULL;
        free_t->n = free_t->cap = 0;
        free_t->next_id = 1;
        free_t->bound = 0;
        free_t->err_pos = -1;
        free_t->err[0] = 0;
        free_t->fs = NULL;
        free_t->fs_n = free_t->fs_cap = 0;
        free_t->fs_next = 1;
        free_t->fs_bound = 0;
        free_t->fs_default = NULL;
        t = free_t;
    }
    Permit();
    return t;
}

static struct ProgName *Find(struct ProgTable *t, ULONG id)
{
    ULONG i;

    for (i = 0; i < t->n; i++)
        if (t->names[i].id == id)
            return &t->names[i];
    return NULL;
}

static struct ProgName *Add(struct ProgTable *t, ULONG id)
{
    struct ProgName *n;
    ULONG cap;
    ULONG i;

    if (t->n == t->cap)
    {
        cap = t->cap ? t->cap * 2 : 16;
        n = (struct ProgName *) AllocVec(cap * sizeof(*n), MEMF_ANY | MEMF_CLEAR);
        if (n == NULL)
            return NULL;
        for (i = 0; i < t->n; i++)
            n[i] = t->names[i];
        if (t->names != NULL)
            FreeVec(t->names);
        t->names = n;
        t->cap = cap;
    }
    n = &t->names[t->n++];
    n->id = id;
    n->p = NULL;
    if (id >= t->next_id)
        t->next_id = id + 1;
    return n;
}

static void Drop(struct ProgTable *t, ULONG i)
{
    VProgL_FreeProg(&t->ctx->core, t->names[i].p);
    t->names[i] = t->names[--t->n];
}

/* --- the interface ------------------------------------------------------------ */

static void I_GenPrograms(LONG n, ULONG *ids)
{
    struct Rgl *r;
    struct ProgTable *t;
    LONG i;

    if ((r = CtxOut("glGenProgramsARB")) == NULL)
        return;
    if (n < 0)
    {
        SetError(&r->core, GL_INVALID_VALUE, "glGenProgramsARB");
        return;
    }
    if ((t = Table(r, TRUE)) == NULL)
    {
        SetError(&r->core, GL_OUT_OF_MEMORY, "glGenProgramsARB");
        return;
    }
    for (i = 0; i < n; i++)
    {
        while (Find(t, t->next_id) != NULL)
            t->next_id++;
        if (Add(t, t->next_id) == NULL)
        {
            SetError(&r->core, GL_OUT_OF_MEMORY, "glGenProgramsARB");
            return;
        }
        ids[i] = t->next_id - 1;
    }
}

static void I_DeletePrograms(LONG n, const ULONG *ids)
{
    struct Rgl *r;
    struct ProgTable *t;
    LONG i;
    ULONG k;

    if ((r = CtxOut("glDeleteProgramsARB")) == NULL)
        return;
    if (n < 0)
    {
        SetError(&r->core, GL_INVALID_VALUE, "glDeleteProgramsARB");
        return;
    }
    if ((t = Table(r, FALSE)) == NULL)
        return;
    for (i = 0; i < n; i++)
    {
        if (ids[i] == 0)
            continue;
        for (k = 0; k < t->n; k++)
            if (t->names[k].id == ids[i])
            {
                if (t->bound == ids[i])
                {
                    VProg_Bind(&r->core, NULL);     /* deleting the bound one binds 0 */
                    t->bound = 0;
                }
                Drop(t, k);
                break;
            }
    }
}

/* Fillers (2026-12-27): what vplarge.c took out of here moved the calls behind
 * by 30 to 62 bytes, off the lines and cache sets they had in 0.76. Functions
 * of n bytes, never called, as vprog.c's: glBindProgramARB, the two parameter
 * calls and all from r2sEnable on are back in them. */
#ifdef __GNUC__
#define PROG_FILL(name, n) \
    static void __attribute__((used, noinline)) name(void) { __asm__ volatile (".skip " #n); }
#else
#define PROG_FILL(name, n)
#endif

PROG_FILL(Prog_Fill0, 2004)

static void I_BindProgram(ULONG target, ULONG id)
{
    struct Rgl *r;
    struct ProgTable *t;
    struct ProgName *n;

    if ((r = CtxOut("glBindProgramARB")) == NULL)
        return;
    if (target != RGLP_VERTEX_PROGRAM_ARB)
    {
        SetError(&r->core, GL_INVALID_ENUM, "glBindProgramARB");
        return;
    }
    if (id == 0)
    {
        if ((t = Table(r, FALSE)) != NULL)
            t->bound = 0;
        if (r->core.vp != NULL)
            VProg_Bind(&r->core, NULL);
        return;
    }
    if ((t = Table(r, TRUE)) == NULL)
    {
        SetError(&r->core, GL_OUT_OF_MEMORY, "glBindProgramARB");
        return;
    }
    n = Find(t, id);
    if (n == NULL && (n = Add(t, id)) == NULL)
    {
        SetError(&r->core, GL_OUT_OF_MEMORY, "glBindProgramARB");
        return;
    }
    if (n->p == NULL)
    {
        n->p = VProgL_NewProg(&r->core);
        if (n->p == NULL)
        {
            SetError(&r->core, GL_OUT_OF_MEMORY, "glBindProgramARB");
            return;
        }
    }
    if (VProg_State(&r->core) == NULL)
    {
        SetError(&r->core, GL_OUT_OF_MEMORY, "glBindProgramARB");
        return;
    }
    t->bound = id;
    VProg_Bind(&r->core, n->p);
}

PROG_FILL(Prog_Fill1, 10)

static void I_ProgramString(ULONG target, ULONG format, LONG len, const void *string)
{
    struct Rgl *r;
    struct ProgTable *t;
    struct ProgName *n;
    const char *why;
    ULONG e;

    if ((r = CtxOut("glProgramStringARB")) == NULL)
        return;
    if (target != RGLP_VERTEX_PROGRAM_ARB)
    {
        SetError(&r->core, GL_INVALID_ENUM, "glProgramStringARB");
        return;
    }
    t = Table(r, TRUE);
    n = (t != NULL && t->bound != 0) ? Find(t, t->bound) : NULL;
    if (n == NULL || n->p == NULL)
    {
        SetError(&r->core, GL_INVALID_OPERATION, "glProgramStringARB");
        return;
    }
    if (format == RGLP_PROGRAM_FORMAT_ASCII_ARB)
    {
        /* v1 has no parser on the Amiga (concept, option B4) */
        t->err_pos = 0;
        CopyStr(t->err, "v1 takes programs compiled with tools/vpcompile.py "
                "(GL_PROGRAM_FORMAT_RVP_RGL)", sizeof(t->err));
        SetError(&r->core, GL_INVALID_OPERATION, "glProgramStringARB");
        return;
    }
    if (format != RGLP_PROGRAM_FORMAT_RVP_RGL)
    {
        SetError(&r->core, GL_INVALID_ENUM, "glProgramStringARB");
        return;
    }
    if (len < 0)
    {
        SetError(&r->core, GL_INVALID_VALUE, "glProgramStringARB");    /* audit lib-2 */
        return;
    }
    why = "no program";
    e = GL_INVALID_OPERATION;
    if (string == NULL
        || (e = VProgL_Load(&r->core, n->p, (const UBYTE *) string, (ULONG) len, &why)) != 0)
    {
        /* all of it is checked first: the object is as it was */
        t->err_pos = 0;
        CopyStr(t->err, why, sizeof(t->err));       /* (CopyStr takes a NULL) */
        SetError(&r->core, e, "glProgramStringARB");
        return;
    }
    t->err_pos = -1;
    t->err[0] = 0;
    VProg_Bind(&r->core, n->p);     /* new inputs and outputs: the format follows */
}

PROG_FILL(Prog_Fill2, 2020)

static void High(struct Rgl *r, ULONG e, const char *where)
{
    if (e != 0)
        SetError(&r->core, e, where);
}

static void I_ProgramEnvParameter(ULONG target, ULONG index, const float *v)
{
    struct Rgl *r;

    if ((r = CtxOut("glProgramEnvParameter4fvARB")) == NULL)
        return;
    if (target != RGLP_VERTEX_PROGRAM_ARB)
    {
        SetError(&r->core, GL_INVALID_ENUM, "glProgramEnvParameter4fvARB");
        return;
    }
    if (index >= VP_MAX_PARAM || v == NULL || VProg_State(&r->core) == NULL)
    {
        /* 96..191 for a large program (vplarge.c), or the error */
        High(r, VProgL_Env(&r->core, index, v), "glProgramEnvParameter4fvARB");
        return;
    }
    VProg_Env(&r->core, index, v);
}

PROG_FILL(Prog_Fill3, 8)

static void I_ProgramLocalParameter(ULONG target, ULONG index, const float *v)
{
    struct Rgl *r;
    struct ProgTable *t;
    struct ProgName *n;

    if ((r = CtxOut("glProgramLocalParameter4fvARB")) == NULL)
        return;
    if (target != RGLP_VERTEX_PROGRAM_ARB)
    {
        SetError(&r->core, GL_INVALID_ENUM, "glProgramLocalParameter4fvARB");
        return;
    }
    if (index >= VP_MAX_PARAM || v == NULL)
    {
        High(r, VProgL_Local(&r->core, index, v), "glProgramLocalParameter4fvARB");
        return;
    }
    t = Table(r, FALSE);
    n = (t != NULL && t->bound != 0) ? Find(t, t->bound) : NULL;
    if (n == NULL || n->p == NULL)
    {
        SetError(&r->core, GL_INVALID_OPERATION, "glProgramLocalParameter4fvARB");
        return;
    }
    VProg_Local(n->p, index, v);
}

PROG_FILL(Prog_Fill4, 2030)

static void I_Enable(ULONG cap, ULONG on)
{
    struct Rgl *r;
    struct ProgTable *t;

    if ((r = CtxOut(on ? "glEnable" : "glDisable")) == NULL)
        return;
    if (cap != RGLP_VERTEX_PROGRAM_ARB && cap != RGLP_FRAGMENT_SHADER_ATI)
    {
        SetError(&r->core, GL_INVALID_ENUM, on ? "glEnable" : "glDisable");
        return;
    }
    if (on && Shell_TaskTable() == NULL)
    {
        /* the draw hooks live in the task's own table */
        if ((t = Table(r, TRUE)) != NULL)
        {
            t->err_pos = -1;
            CopyStr(t->err, "this task has the shared dispatch table (more than 32 tasks)",
                    sizeof(t->err));
        }
        SetError(&r->core, GL_INVALID_OPERATION, "glEnable");
        return;
    }
    if (VProg_State(&r->core) == NULL)
    {
        SetError(&r->core, GL_OUT_OF_MEMORY, "glEnable");
        return;
    }
    Rgltab_Arm(&r->core);           /* the table follows the state from now on */
    if (cap == RGLP_FRAGMENT_SHADER_ATI)
        VProg_FsEnable(&r->core, on);
    else
        VProg_Enable(&r->core, on);
}

static ULONG I_IsProgram(ULONG id)
{
    struct Rgl *r;
    struct ProgTable *t;
    struct ProgName *n;

    if ((r = CtxOut("glIsProgramARB")) == NULL || id == 0 || (t = Table(r, FALSE)) == NULL)
        return 0;
    n = Find(t, id);
    return (n != NULL && n->p != NULL) ? 1UL : 0UL;
}

static void I_GetProgramiv(ULONG target, ULONG pname, LONG *params)
{
    struct Rgl *r;
    struct ProgTable *t;
    struct ProgName *n;

    if (params == NULL || (r = CtxOut("glGetProgramivARB")) == NULL)
        return;
    if (target != RGLP_VERTEX_PROGRAM_ARB)
    {
        SetError(&r->core, GL_INVALID_ENUM, "glGetProgramivARB");
        return;
    }
    t = Table(r, FALSE);
    n = (t != NULL && t->bound != 0) ? Find(t, t->bound) : NULL;
    switch (pname)
    {
    case RGLP_MAX_PROGRAM_INSTRUCTIONS_ARB:
    case RGLP_MAX_PROGRAM_NATIVE_INSTRUCTIONS_ARB:
        *params = VPL_MAX_INST;     /* over 64: a large program, 2026-12-27 (vplarge.c) */
        break;
    case RGLP_MAX_PROGRAM_PARAMETERS_ARB:
    case RGLP_MAX_PROGRAM_LOCAL_PARAMETERS_ARB:
    case RGLP_MAX_PROGRAM_ENV_PARAMETERS_ARB:
        *params = VPL_MAX_PARAM;
        break;
    case RGLP_MAX_PROGRAM_TEMPORARIES_ARB:
        *params = 12;
        break;
    case RGLP_MAX_PROGRAM_ATTRIBS_ARB:
        *params = 12;
        break;
    case RGLP_PROGRAM_BINDING_ARB:
        *params = (LONG) (t != NULL ? t->bound : 0);
        break;
    case RGLP_PROGRAM_ERROR_POSITION_ARB:
        *params = t != NULL ? t->err_pos : -1;
        break;
    case RGLP_MAX_PROGRAM_NATIVE_TEMPORARIES_ARB:
    case RGLP_MAX_PROGRAM_NATIVE_ATTRIBS_ARB:
        *params = 12;
        break;
    case RGLP_MAX_PROGRAM_NATIVE_PARAMETERS_ARB:
        *params = VPL_MAX_PARAM;
        break;
    case RGLP_MAX_PROGRAM_ADDRESS_REGISTERS_ARB:
    case RGLP_MAX_PROGRAM_NATIVE_ADDRESS_REGISTERS_ARB:
        *params = 1;                /* ARL and relative addressing since 0.74 */
        break;
    case RGLP_PROGRAM_ADDRESS_REGISTERS_ARB:
    case RGLP_PROGRAM_NATIVE_ADDRESS_REGISTERS_ARB:
        *params = (n != NULL && n->p != NULL && n->p->loaded) ? (LONG) n->p->naddr : 0;
        break;
    /* the bound program's own counts: 0 while none was loaded */
    case RGLP_PROGRAM_INSTRUCTIONS_ARB:
    case RGLP_PROGRAM_NATIVE_INSTRUCTIONS_ARB:
        *params = (n != NULL && n->p != NULL && n->p->loaded) ? (LONG) n->p->ninstr : 0;
        break;
    case RGLP_PROGRAM_TEMPORARIES_ARB:
    case RGLP_PROGRAM_NATIVE_TEMPORARIES_ARB:
        *params = (n != NULL && n->p != NULL && n->p->loaded) ? (LONG) n->p->ntemps : 0;
        break;
    case RGLP_PROGRAM_PARAMETERS_ARB:
    case RGLP_PROGRAM_NATIVE_PARAMETERS_ARB:
        *params = (n != NULL && n->p != NULL && n->p->loaded) ? (LONG) n->p->nparams : 0;
        break;
    case RGLP_PROGRAM_ATTRIBS_ARB:
    case RGLP_PROGRAM_NATIVE_ATTRIBS_ARB:
        *params = (n != NULL && n->p != NULL && n->p->loaded) ? (LONG) Bits(n->p->inputs) : 0;
        break;
    case RGLP_PROGRAM_LENGTH_ARB:
        *params = (n != NULL && n->p != NULL && n->p->loaded) ? (LONG) n->p->length : 0;
        break;
    case RGLP_PROGRAM_UNDER_NATIVE_LIMITS_ARB:
        /* a loaded program is within them: the load refuses the rest */
        *params = (n != NULL && n->p != NULL && n->p->loaded) ? 1 : 0;
        break;
    case RGLP_PROGRAM_FORMAT_ARB:
        *params = (LONG) ((n != NULL && n->p != NULL && n->p->loaded)
                          ? RGLP_PROGRAM_FORMAT_RVP_RGL : RGLP_PROGRAM_FORMAT_ASCII_ARB);
        break;
    default:
        SetError(&r->core, GL_INVALID_ENUM, "glGetProgramivARB");
        break;
    }
}

static const char *I_ErrorString(void)
{
    struct Rgl *r;
    struct ProgTable *t;

    if ((r = Ctx()) == NULL || (t = Table(r, FALSE)) == NULL)
        return "";
    return t->err;
}

/* --- ATI_fragment_shader ------------------------------------------------------- */

static struct FsName *FsFind(struct ProgTable *t, ULONG id)
{
    ULONG i;

    for (i = 0; i < t->fs_n; i++)
        if (t->fs[i].id == id)
            return &t->fs[i];
    return NULL;
}

static struct FsName *FsAdd(struct ProgTable *t, ULONG id)
{
    struct FsName *n;
    ULONG cap, i;

    if (t->fs_n == t->fs_cap)
    {
        cap = t->fs_cap ? t->fs_cap * 2 : 16;
        n = (struct FsName *) AllocVec(cap * sizeof(*n), MEMF_ANY | MEMF_CLEAR);
        if (n == NULL)
            return NULL;
        for (i = 0; i < t->fs_n; i++)
            n[i] = t->fs[i];
        if (t->fs != NULL)
            FreeVec(t->fs);
        t->fs = n;
        t->fs_cap = cap;
    }
    n = &t->fs[t->fs_n++];
    n->id = id;
    n->f = NULL;
    return n;
}

/* The bound shader: a named one, or name 0's default (fshader.h: name 0
 * can be defined and drawn, as in Mesa; audit fcore-7), or NULL */
static struct CoreFShader *FsBound(struct ProgTable *t)
{
    struct FsName *n;

    if (t == NULL)
        return NULL;
    if (t->fs_bound == 0)
        return t->fs_default;
    if ((n = FsFind(t, t->fs_bound)) == NULL)
        return NULL;
    return n->f;
}

/* The bound shader being defined (between Begin and End), or NULL */
static struct CoreFShader *FsOpen(struct ProgTable *t)
{
    struct CoreFShader *f;

    f = FsBound(t);
    return (f != NULL && FShader_Compiling(f)) ? f : NULL;
}

static void FsNote(struct Core *c, ULONG e, const char *where)
{
    if (e != 0)
        SetError(c, e, where);
}

static ULONG I_GenFragmentShaders(ULONG range)
{
    struct Rgl *r;
    struct ProgTable *t;
    ULONG first, i;

    if ((r = CtxOut("glGenFragmentShadersATI")) == NULL)
        return 0;
    if (range == 0)
    {
        SetError(&r->core, GL_INVALID_VALUE, "glGenFragmentShadersATI");
        return 0;
    }
    if ((t = Table(r, TRUE)) == NULL)
    {
        SetError(&r->core, GL_OUT_OF_MEMORY, "glGenFragmentShadersATI");
        return 0;
    }
    if (FsOpen(t) != NULL)
    {
        SetError(&r->core, GL_INVALID_OPERATION, "glGenFragmentShadersATI");
        return 0;
    }
    /* range consecutive unused names */
    first = t->fs_next;
    for (i = 0; i < range; i++)
        if (FsFind(t, first + i) != NULL)
        {
            first = first + i + 1;
            i = (ULONG) -1;         /* start over after the taken one */
        }
    for (i = 0; i < range; i++)
        if (FsAdd(t, first + i) == NULL)
        {
            SetError(&r->core, GL_OUT_OF_MEMORY, "glGenFragmentShadersATI");
            return 0;
        }
    t->fs_next = first + range;
    return first;
}

static void I_BindFragmentShader(ULONG id)
{
    struct Rgl *r;
    struct ProgTable *t;
    struct FsName *n;

    if ((r = CtxOut("glBindFragmentShaderATI")) == NULL)
        return;
    t = Table(r, TRUE);
    if (t == NULL)
    {
        SetError(&r->core, GL_OUT_OF_MEMORY, "glBindFragmentShaderATI");
        return;
    }
    if (FsOpen(t) != NULL)
    {
        SetError(&r->core, GL_INVALID_OPERATION, "glBindFragmentShaderATI");
        return;
    }
    if (id == 0)
    {
        t->fs_bound = 0;
        if (r->core.vp != NULL)
            VProg_FsBind(&r->core, t->fs_default);  /* the default shader (NULL: never defined) */
        return;
    }
    n = FsFind(t, id);
    if (n == NULL && (n = FsAdd(t, id)) == NULL)
    {
        SetError(&r->core, GL_OUT_OF_MEMORY, "glBindFragmentShaderATI");
        return;
    }
    if (n->f == NULL)
    {
        n->f = (struct CoreFShader *) AllocVec(sizeof(struct CoreFShader), MEMF_ANY | MEMF_CLEAR);
        if (n->f == NULL)
        {
            SetError(&r->core, GL_OUT_OF_MEMORY, "glBindFragmentShaderATI");
            return;
        }
        FShader_Init(n->f);
    }
    if (VProg_State(&r->core) == NULL)
    {
        SetError(&r->core, GL_OUT_OF_MEMORY, "glBindFragmentShaderATI");
        return;
    }
    t->fs_bound = id;
    VProg_FsBind(&r->core, n->f);
}

static void I_DeleteFragmentShader(ULONG id)
{
    struct Rgl *r;
    struct ProgTable *t;
    ULONG i;

    if ((r = CtxOut("glDeleteFragmentShaderATI")) == NULL || id == 0 || (t = Table(r, FALSE)) == NULL)
        return;
    if (FsOpen(t) != NULL)
    {
        SetError(&r->core, GL_INVALID_OPERATION, "glDeleteFragmentShaderATI");
        return;
    }
    for (i = 0; i < t->fs_n; i++)
        if (t->fs[i].id == id)
        {
            if (t->fs_bound == id)
            {
                t->fs_bound = 0;    /* deleting the bound one binds 0 */
                VProg_FsBind(&r->core, t->fs_default);
            }
            if (t->fs[i].f != NULL)
                FreeVec(t->fs[i].f);
            t->fs[i] = t->fs[--t->fs_n];
            return;
        }
}

static void I_BeginFragmentShader(void)
{
    struct Rgl *r;
    struct CoreFShader *f;
    struct ProgTable *t;

    if ((r = CtxOut("glBeginFragmentShaderATI")) == NULL)
        return;
    t = Table(r, TRUE);
    if (t != NULL && t->fs_bound == 0 && t->fs_default == NULL)
    {
        /* name 0 defined for the first time: its object now */
        t->fs_default = (struct CoreFShader *) AllocVec(sizeof(struct CoreFShader), MEMF_ANY | MEMF_CLEAR);
        if (t->fs_default == NULL || VProg_State(&r->core) == NULL)
        {
            SetError(&r->core, GL_OUT_OF_MEMORY, "glBeginFragmentShaderATI");
            return;
        }
        FShader_Init(t->fs_default);
        VProg_FsBind(&r->core, t->fs_default);
    }
    f = FsBound(t);
    if (f == NULL)
    {
        SetError(&r->core, GL_INVALID_OPERATION, "glBeginFragmentShaderATI");
        return;
    }
    FsNote(&r->core, FShader_Begin(f), "glBeginFragmentShaderATI");
}

static void I_EndFragmentShader(void)
{
    struct Rgl *r;
    struct CoreFShader *f;

    if ((r = CtxOut("glEndFragmentShaderATI")) == NULL)
        return;
    f = FsBound(Table(r, FALSE));
    if (f == NULL)
    {
        SetError(&r->core, GL_INVALID_OPERATION, "glEndFragmentShaderATI");
        return;
    }
    FsNote(&r->core, FShader_End(f), "glEndFragmentShaderATI");
    VProg_FsChanged(&r->core);      /* compile again; an ended shader now counts */
}

static void I_PassTexCoord(ULONG dst, ULONG coord, ULONG swizzle)
{
    struct Rgl *r;
    struct CoreFShader *f;

    if ((r = CtxOut("glPassTexCoordATI")) == NULL)
        return;
    f = FsBound(Table(r, FALSE));
    if (f == NULL)
    {
        SetError(&r->core, GL_INVALID_OPERATION, "glPassTexCoordATI");
        return;
    }
    FsNote(&r->core, FShader_PassTexCoord(f, dst, coord, swizzle), "glPassTexCoordATI");
}

static void I_SampleMap(ULONG dst, ULONG interp, ULONG swizzle)
{
    struct Rgl *r;
    struct CoreFShader *f;

    if ((r = CtxOut("glSampleMapATI")) == NULL)
        return;
    f = FsBound(Table(r, FALSE));
    if (f == NULL)
    {
        SetError(&r->core, GL_INVALID_OPERATION, "glSampleMapATI");
        return;
    }
    FsNote(&r->core, FShader_SampleMap(f, dst, interp, swizzle), "glSampleMapATI");
}

/* the front's argument array: argc x (arg, rep, mod) */
static ULONG Args(struct CoreFSArg *a, ULONG argc, const ULONG *args)
{
    ULONG i;

    if (args == NULL || argc < 1 || argc > 3)
        return 0;
    for (i = 0; i < argc; i++)
    {
        a[i].index = args[i * 3];
        a[i].rep = args[i * 3 + 1];
        a[i].mod = args[i * 3 + 2];
    }
    return argc;
}

static void I_ColorFragmentOp(ULONG op, ULONG dst, ULONG mask, ULONG mod, ULONG argc, const ULONG *args)
{
    struct Rgl *r;
    struct CoreFShader *f;
    struct CoreFSArg a[3];

    if ((r = CtxOut("glColorFragmentOpATI")) == NULL)
        return;
    f = FsBound(Table(r, FALSE));
    if (f == NULL)
    {
        SetError(&r->core, GL_INVALID_OPERATION, "glColorFragmentOpATI");
        return;
    }
    if (Args(a, argc, args) == 0)
    {
        SetError(&r->core, GL_INVALID_VALUE, "glColorFragmentOpATI");
        return;
    }
    FsNote(&r->core, FShader_ColorOp(f, op, dst, mask, mod, argc, a), "glColorFragmentOpATI");
}

static void I_AlphaFragmentOp(ULONG op, ULONG dst, ULONG mod, ULONG argc, const ULONG *args)
{
    struct Rgl *r;
    struct CoreFShader *f;
    struct CoreFSArg a[3];

    if ((r = CtxOut("glAlphaFragmentOpATI")) == NULL)
        return;
    f = FsBound(Table(r, FALSE));
    if (f == NULL)
    {
        SetError(&r->core, GL_INVALID_OPERATION, "glAlphaFragmentOpATI");
        return;
    }
    if (Args(a, argc, args) == 0)
    {
        SetError(&r->core, GL_INVALID_VALUE, "glAlphaFragmentOpATI");
        return;
    }
    FsNote(&r->core, FShader_AlphaOp(f, op, dst, mod, argc, a), "glAlphaFragmentOpATI");
}

static void I_SetFragmentShaderConstant(ULONG dst, const float *v)
{
    struct Rgl *r;
    struct CoreFShader *f;
    struct CoreVPState *s;

    if (v == NULL || (r = CtxOut("glSetFragmentShaderConstantATI")) == NULL)
        return;
    f = FsOpen(Table(r, FALSE));
    if (f != NULL)
    {
        /* inside Begin/End: the shader's own constant */
        FsNote(&r->core, FShader_SetConstant(f, dst, v), "glSetFragmentShaderConstantATI");
        return;
    }
    if ((s = VProg_State(&r->core)) == NULL)
    {
        SetError(&r->core, GL_OUT_OF_MEMORY, "glSetFragmentShaderConstantATI");
        return;
    }
    FsNote(&r->core, FShader_SetGlobalConstant(&s->fs_global[0][0], dst, v), "glSetFragmentShaderConstantATI");
    VProg_FsChanged(&r->core);      /* the image holds the constants */
}

static const struct RglProgIface iface =
{
    RGLPROG_MAGIC,
    RGLPROG_VERSION,
    sizeof(struct RglProgIface),
    Back_IdString,
    I_GenPrograms,
    I_DeletePrograms,
    I_BindProgram,
    I_ProgramString,
    I_ProgramEnvParameter,
    I_ProgramLocalParameter,
    I_Enable,
    I_IsProgram,
    I_GetProgramiv,
    I_ErrorString,
    I_GenFragmentShaders,
    I_BindFragmentShader,
    I_DeleteFragmentShader,
    I_BeginFragmentShader,
    I_EndFragmentShader,
    I_PassTexCoord,
    I_SampleMap,
    I_ColorFragmentOp,
    I_AlphaFragmentOp,
    I_SetFragmentShaderConstant
};

const struct RglProgIface *RglProg_IfaceBase(void)
{
    return &iface;
}

/* The context goes: its programs and its table (rgldlfix.c Rgldl_Free, so
 * before Compat_Free and the core's own end) */
void RglProg_Free(void *rgl)
{
    struct Rgl *r;
    struct ProgTable *t;

    r = (struct Rgl *) rgl;
    t = Table(r, FALSE);
    if (r->core.vp != NULL)
        VProg_Free(&r->core);
    if (t == NULL)
        return;
    while (t->n > 0)
        Drop(t, t->n - 1);
    if (t->names != NULL)
        FreeVec(t->names);
    while (t->fs_n > 0)
    {
        t->fs_n--;
        if (t->fs[t->fs_n].f != NULL)
            FreeVec(t->fs[t->fs_n].f);
    }
    if (t->fs != NULL)
        FreeVec(t->fs);
    t->fs = NULL;
    t->fs_cap = 0;
    if (t->fs_default != NULL)
        FreeVec(t->fs_default);
    t->fs_default = NULL;
    Forbid();
    t->names = NULL;
    t->cap = 0;
    t->ctx = NULL;
    Permit();
}

/* 2026-12-27: what is linked behind keeps its place (vplarge.c took more
 * out of here than its calls brought) */
const unsigned char RglProg_Pad[16 + 62] = { 0x52 };   /* the fillers and this: 6 KB, no cache set moves */
