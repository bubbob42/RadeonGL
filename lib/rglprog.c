/*
 * rglprog.c -- vertex-program objects and the private interface that
 * dx81shaders.library calls (rglprog.h; 2026-12-03, branch dx81shaders).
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

#define TABLES 16                   /* contexts with programs at once */

struct ProgName
{
    ULONG id;
    struct CoreVProg *p;            /* NULL: generated, not yet bound */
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

static void CopyStr(char *d, const char *s, ULONG n)
{
    ULONG i;

    for (i = 0; s != NULL && s[i] != 0 && i < n - 1; i++)
        d[i] = s[i];
    d[i] = 0;
}

/* The calling task's current context, or NULL */
static struct Rgl *Ctx(void)
{
    MGLDispatchTable *t;

    t = Shell_TaskTable();
    if (t == NULL || t->currentContext == NULL)
        return NULL;
    return (struct Rgl *) *t->currentContext;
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

    ReadEnv();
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
    if (t->names[i].p != NULL)
        FreeVec(t->names[i].p);
    t->names[i] = t->names[--t->n];
}

/* --- the interface ------------------------------------------------------------ */

static void I_GenPrograms(LONG n, ULONG *ids)
{
    struct Rgl *r;
    struct ProgTable *t;
    LONG i;

    if ((r = Ctx()) == NULL)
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

    if ((r = Ctx()) == NULL)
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

static void I_BindProgram(ULONG target, ULONG id)
{
    struct Rgl *r;
    struct ProgTable *t;
    struct ProgName *n;

    if ((r = Ctx()) == NULL)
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
        n->p = (struct CoreVProg *) AllocVec(sizeof(struct CoreVProg), MEMF_ANY | MEMF_CLEAR);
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

static void I_ProgramString(ULONG target, ULONG format, LONG len, const void *string)
{
    struct Rgl *r;
    struct ProgTable *t;
    struct ProgName *n;
    const char *why;

    if ((r = Ctx()) == NULL)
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
    if (len < 0 || string == NULL || VProg_Load(n->p, (const UBYTE *) string, (ULONG) len, &why) != 0)
    {
        t->err_pos = 0;
        CopyStr(t->err, why != NULL ? why : "no program", sizeof(t->err));
        SetError(&r->core, GL_INVALID_OPERATION, "glProgramStringARB");
        return;
    }
    t->err_pos = -1;
    t->err[0] = 0;
    VProg_Bind(&r->core, n->p);     /* new inputs and outputs: the format follows */
}

static void I_ProgramEnvParameter(ULONG target, ULONG index, const float *v)
{
    struct Rgl *r;

    if ((r = Ctx()) == NULL)
        return;
    if (target != RGLP_VERTEX_PROGRAM_ARB)
    {
        SetError(&r->core, GL_INVALID_ENUM, "glProgramEnvParameter4fvARB");
        return;
    }
    if (index >= VP_MAX_PARAM || v == NULL)
    {
        SetError(&r->core, GL_INVALID_VALUE, "glProgramEnvParameter4fvARB");
        return;
    }
    if (VProg_State(&r->core) == NULL)
    {
        SetError(&r->core, GL_OUT_OF_MEMORY, "glProgramEnvParameter4fvARB");
        return;
    }
    VProg_Env(&r->core, index, v);
}

static void I_ProgramLocalParameter(ULONG target, ULONG index, const float *v)
{
    struct Rgl *r;
    struct ProgTable *t;
    struct ProgName *n;

    if ((r = Ctx()) == NULL)
        return;
    if (target != RGLP_VERTEX_PROGRAM_ARB)
    {
        SetError(&r->core, GL_INVALID_ENUM, "glProgramLocalParameter4fvARB");
        return;
    }
    if (index >= VP_MAX_PARAM || v == NULL)
    {
        SetError(&r->core, GL_INVALID_VALUE, "glProgramLocalParameter4fvARB");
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

static void I_Enable(ULONG cap, ULONG on)
{
    struct Rgl *r;
    struct ProgTable *t;

    if ((r = Ctx()) == NULL)
        return;
    if (cap != RGLP_VERTEX_PROGRAM_ARB)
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
    VProg_Enable(&r->core, on);
}

static ULONG I_IsProgram(ULONG id)
{
    struct Rgl *r;
    struct ProgTable *t;
    struct ProgName *n;

    if ((r = Ctx()) == NULL || id == 0 || (t = Table(r, FALSE)) == NULL)
        return 0;
    n = Find(t, id);
    return (n != NULL && n->p != NULL) ? 1UL : 0UL;
}

static void I_GetProgramiv(ULONG target, ULONG pname, LONG *params)
{
    struct Rgl *r;
    struct ProgTable *t;
    struct ProgName *n;

    if ((r = Ctx()) == NULL || params == NULL)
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
        *params = VP_MAX_INST;
        break;
    case RGLP_MAX_PROGRAM_PARAMETERS_ARB:
    case RGLP_MAX_PROGRAM_LOCAL_PARAMETERS_ARB:
    case RGLP_MAX_PROGRAM_ENV_PARAMETERS_ARB:
        *params = VP_MAX_PARAM;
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
    case RGLP_PROGRAM_INSTRUCTIONS_ARB:
        *params = (n != NULL && n->p != NULL) ? (LONG) n->p->ninstr : 0;
        break;
    case RGLP_PROGRAM_FORMAT_ARB:
        *params = (LONG) RGLP_PROGRAM_FORMAT_RVP_RGL;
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
    I_ErrorString
};

const struct RglProgIface *RglProg_Iface(void)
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
    Forbid();
    t->names = NULL;
    t->cap = 0;
    t->ctx = NULL;
    Permit();
}
