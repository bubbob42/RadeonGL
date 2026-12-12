/*
 * rgl31.c -- minigl.library 31.0's slots 206-275 (docs/plan-v31-2026-12.md,
 * 2026-12-12). Linked behind everything (Makefile RGL31_LAST), so none of
 * this moves the code GLQuake runs; the stubs of the slots still without
 * code sit in the generated rgl_dispatch31.c, also linked last.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <libraries/minigl_dispatch.h>

#include "rgl_dispatch.h"
#include "rgl.h"
#include "rglint.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "rgltable.h"

extern const MGLDispatchTable MiniGLDispatchTable;     /* rgl_dispatch.c */

/* --- 258 glDrawRangeElements (M0) ------------------------------------------
 * The range is a promise about the indices, nothing more: the call is
 * glDrawElements. It goes through the task's table, not straight to the
 * hook, so whatever the table points glDrawElements at right now (a display
 * list being recorded, a polygon mode, a vertex program, a big lock in
 * pieces: rgltable.c, rgldlist.c) sees this draw too. */
void Hook_GLDrawRangeElements(GLcontext context, GLenum mode, GLuint start, GLuint end,
                              GLsizei count, GLenum type, const GLvoid *indices)
{
    struct Rgl *r;
    MGLDispatchTable *t;

    r = (struct Rgl *) context;
    if (r == NULL)
        return;
    if (end < start || count < 0)
    {
        Core_Error(&r->core, GL_INVALID_VALUE);
        return;
    }
    t = Shell_TaskTable();
    if (t != NULL)
        t->GLDrawElements(context, mode, count, type, indices);
    else
        MiniGLDispatchTable.GLDrawElements(context, mode, count, type, indices);
}

/* --- The glGet slots: the names of minigl.library 31's features ------------
 * rgl31.c holds the five glGet slots; a name of the 31 slots is answered
 * here, every other one goes on to the hook that held the slot before
 * (renamed alone, so rgl.o, rglss.o and rglcompat.o keep their bytes). A
 * feature without code answers what a program must see to leave it alone:
 * 0 stencil and accumulation bits (GLBench reads 0 bits as "not offered"). */
static ULONG V31BufQuery(struct Rgl *r, GLenum pname, float *v);    /* M2, below */

static ULONG V31Query(struct Rgl *r, GLenum pname, float *v)
{
    switch (pname)
    {
        case GL_STENCIL_BITS:
        case GL_ACCUM_RED_BITS:
        case GL_ACCUM_GREEN_BITS:
        case GL_ACCUM_BLUE_BITS:
        case GL_ACCUM_ALPHA_BITS:
            v[0] = 0.0f;
            return 1;
        /* glDrawRangeElements: the sizes it draws best at -- a lock's
         * vertices go through in pieces anyway (rglsplit.c) */
        case GL_MAX_ELEMENTS_VERTICES:
        case GL_MAX_ELEMENTS_INDICES:
            v[0] = 65536.0f;
            return 1;
    }
    return V31BufQuery(r, pname, v);
}

void Hook_GLGetFloatv(GLcontext context, GLenum pname, GLfloat *params)
{
    float v[16];
    ULONG n;
    ULONG i;

    if (context != NULL && params != NULL && (n = V31Query((struct Rgl *) context, pname, v)) != 0)
    {
        for (i = 0; i < n; i++)
            params[i] = v[i];
        return;
    }
    RglHook_GLGetFloatv(context, pname, params);
}

void Hook_GLGetIntegerv(GLcontext context, GLenum pname, GLint *params)
{
    float v[16];
    ULONG n;
    ULONG i;

    if (context != NULL && params != NULL && (n = V31Query((struct Rgl *) context, pname, v)) != 0)
    {
        for (i = 0; i < n; i++)
            params[i] = (GLint) Core_Floor(v[i] + 0.5f);
        return;
    }
    RglHook_GLGetIntegerv(context, pname, params);
}

void Hook_GLGetBooleanv(GLcontext context, GLenum pname, GLboolean *params)
{
    float v[16];
    ULONG n;
    ULONG i;

    if (context != NULL && params != NULL && (n = V31Query((struct Rgl *) context, pname, v)) != 0)
    {
        for (i = 0; i < n; i++)
            params[i] = (v[i] != 0.0f) ? GL_TRUE : GL_FALSE;
        return;
    }
    RglHook_GLGetBooleanv(context, pname, params);
}

void Hook_GLGetDoublev(GLcontext context, GLenum pname, GLdouble *params)
{
    float v[16];
    ULONG n;
    ULONG i;

    if (context != NULL && params != NULL && (n = V31Query((struct Rgl *) context, pname, v)) != 0)
    {
        for (i = 0; i < n; i++)
            params[i] = (GLdouble) v[i];
        return;
    }
    SsHook_GLGetDoublev(context, pname, params);
}

/* glGetString: the extension names of the 31 features, after the rest
 * (built once: the list does not change while the library is loaded) */
static char ext31[2048];

static void Cat(char *d, ULONG size, const char *s)
{
    ULONG n;

    for (n = 0; n < size - 1 && d[n] != 0; n++)
        ;
    while (n < size - 1 && *s != 0)
        d[n++] = *s++;
    d[n] = 0;
}

const GLubyte *Hook_GLGetString(GLcontext context, GLenum name)
{
    const GLubyte *s;

    s = SsHook_GLGetString(context, name);
    if (s == NULL || name != GL_EXTENSIONS)
        return s;
    if (ext31[0] == 0)
    {
        Cat(ext31, sizeof(ext31), (const char *) s);
        Cat(ext31, sizeof(ext31), " GL_ARB_vertex_buffer_object");     /* M2 */
    }
    return (const GLubyte *) ext31;
}

/* --- M1: texture parameters as floats and vectors, the palette's sub-table --
 * The core's part is core31.c. Like rgl.c's hooks, each notes the first GL
 * error with its call for the log. (Inside a display list these run at
 * once: rgldlist.c records the 29.1 calls only.) */
#define NOTE31(r, name, arg) \
    if ((r)->core.error != 0 && (r)->err_where == NULL) \
    { \
        (r)->err_where = (name); \
        (r)->err_arg = (ULONG) (arg); \
    }

void Hook_GLTexParameterf(GLcontext context, GLenum target, GLenum pname, GLfloat param)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_TexParameterf(&r->core, target, pname, param);
    NOTE31(r, "glTexParameterf", pname);
}

void Hook_GLTexParameterfv(GLcontext context, GLenum target, GLenum pname, const GLfloat *params)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_TexParameterfv(&r->core, target, pname, params);
    NOTE31(r, "glTexParameterfv", pname);
}

void Hook_GLTexParameteriv(GLcontext context, GLenum target, GLenum pname, const GLint *params)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_TexParameteriv(&r->core, target, pname, (const LONG *) params);
    NOTE31(r, "glTexParameteriv", pname);
}

void Hook_GLGetTexParameterfv(GLcontext context, GLenum target, GLenum pname, GLfloat *params)
{
    struct Rgl *r;
    float v[4];
    ULONG n;
    ULONG i;

    if ((r = (struct Rgl *) context) == NULL || params == NULL)
        return;
    n = Core31_GetTexParameter(&r->core, target, pname, v);
    for (i = 0; i < n; i++)
        params[i] = v[i];
    NOTE31(r, "glGetTexParameterfv", pname);
}

void Hook_GLGetTexParameteriv(GLcontext context, GLenum target, GLenum pname, GLint *params)
{
    struct Rgl *r;
    float v[4];
    ULONG n;
    ULONG i;

    if ((r = (struct Rgl *) context) == NULL || params == NULL)
        return;
    n = Core31_GetTexParameter(&r->core, target, pname, v);
    for (i = 0; i < n; i++)
    {
        /* a colour maps to the whole integer range (GL 1.1 6.1.2) */
        if (pname == GL_TEXTURE_BORDER_COLOR)
            params[i] = (v[i] >= 1.0f) ? 0x7fffffffL : (GLint) Core_Floor(v[i] * 2147483647.0f);
        else
            params[i] = (GLint) Core_Floor(v[i] + 0.5f);
    }
    NOTE31(r, "glGetTexParameteriv", pname);
}

void Hook_GLColorSubTable(GLcontext context, GLenum target, GLsizei start, GLsizei count,
                          GLenum format, GLenum type, const GLvoid *data)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_ColorSubTable(&r->core, target, start, count, format, type, data);
    NOTE31(r, "glColorSubTable", target);
}

void Hook_GLGetColorTable(GLcontext context, GLenum target, GLenum format, GLenum type, GLvoid *table)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_GetColorTable(&r->core, target, format, type, table);
    NOTE31(r, "glGetColorTable", target);
}

void Hook_GLGetColorTableParameterfv(GLcontext context, GLenum target, GLenum pname, GLfloat *params)
{
    struct Rgl *r;
    float v[4];
    ULONG n;
    ULONG i;

    if ((r = (struct Rgl *) context) == NULL || params == NULL)
        return;
    n = Core31_GetColorTableParameter(&r->core, target, pname, v);
    for (i = 0; i < n; i++)
        params[i] = v[i];
    NOTE31(r, "glGetColorTableParameterfv", pname);
}

void Hook_GLGetColorTableParameteriv(GLcontext context, GLenum target, GLenum pname, GLint *params)
{
    struct Rgl *r;
    float v[4];
    ULONG n;
    ULONG i;

    if ((r = (struct Rgl *) context) == NULL || params == NULL)
        return;
    n = Core31_GetColorTableParameter(&r->core, target, pname, v);
    for (i = 0; i < n; i++)
        params[i] = (GLint) Core_Floor(v[i] + 0.5f);
    NOTE31(r, "glGetColorTableParameteriv", pname);
}

/* --- M2: vertex buffer objects (slots 206-214) ----------------------------------
 * A buffer's storage is fast RAM (AllocVec): RadeonGL copies the vertices
 * into its stream at each draw, so a buffer is never read by the card, and
 * glMapBuffer can hand out its storage as it is (Picasso96 moves video RAM
 * that is not locked: a pointer into it could not be given away).
 *
 * gl*Pointer with an array buffer bound takes an offset into it: the task's
 * pointer slots point at the wrappers below from the first time the task
 * binds an array buffer (never before: a program without VBOs, GLQuake, runs
 * exactly the code it ran). They make the offset an address and remember
 * where each array points, so glBufferData that moves a buffer's storage
 * can point its arrays again (in the order they were set: an interleaved
 * call and a later single pointer). glDrawElements with an element array
 * buffer bound takes an offset too: rgltable.c's EBO group (TAB_EBO) sends
 * it to V31_Ebo_GLDrawElements while one is bound, in front of whatever
 * else the table needs (vertex programs, polygon modes, big locks). */

#define V31_VA      0
#define V31_CA      1
#define V31_NA      2
#define V31_IA      3
#define V31_EA      4
#define V31_IL      5                       /* glInterleavedArrays */
#define V31_TA      6                       /* + the client unit */
#define V31_ARRAYS  (V31_TA + CORE_UNITS)

struct V31Buf
{
    struct V31Buf *next;
    ULONG name;
    ULONG size;
    ULONG usage;
    UBYTE *data;                /* AllocVec'd, size bytes; NULL: no storage yet */
    ULONG mapped, access;
    ULONG bound_once;           /* a name from glGenBuffers is a buffer from its first bind */
    ULONG gen;                  /* counts writes to it */
    /* the last element draw's index range (V31_Ebo_GLDrawElements), valid
     * while gen is r_gen and the draw the same */
    ULONG r_gen, r_off, r_count, r_type, r_min, r_max, r_valid;
};

struct V31Arr
{
    ULONG buf;                  /* the buffer it points into, 0: the program's memory */
    ULONG off;
    LONG size;
    ULONG type;                 /* glInterleavedArrays: its format */
    LONG stride;
    ULONG seq;                  /* when it was set */
};

struct V31Ctx
{
    struct V31Ctx *next;
    struct Rgl *r;
    struct V31Buf *bufs;
    ULONG next_name;
    ULONG bind_array, bind_element;
    ULONG seq;
    struct V31Arr arr[V31_ARRAYS];
    MGLDispatchTable *table;    /* the task table whose pointer slots point here */
};

static struct V31Ctx *v31_list = NULL;

static struct V31Ctx *V31Of(struct Rgl *r, BOOL make)
{
    struct V31Ctx *v;

    Forbid();
    for (v = v31_list; v != NULL && v->r != r; v = v->next)
        ;
    Permit();
    if (v != NULL || !make)
        return v;
    v = (struct V31Ctx *) AllocVec(sizeof(*v), MEMF_ANY | MEMF_CLEAR);
    if (v == NULL)
        return NULL;
    v->r = r;
    v->next_name = 1;
    Forbid();
    v->next = v31_list;
    v31_list = v;
    Permit();
    return v;
}

static struct V31Buf *FindBuf(struct V31Ctx *v, ULONG name)
{
    struct V31Buf *b;

    for (b = v->bufs; b != NULL && b->name != name; b = b->next)
        ;
    return b;
}

static struct V31Buf *MakeBuf(struct V31Ctx *v, ULONG name)
{
    struct V31Buf *b;

    b = FindBuf(v, name);
    if (b != NULL)
        return b;
    b = (struct V31Buf *) AllocVec(sizeof(*b), MEMF_ANY | MEMF_CLEAR);
    if (b == NULL)
        return NULL;
    b->name = name;
    b->usage = GL_STATIC_DRAW;
    b->access = GL_READ_WRITE;
    b->next = v->bufs;
    v->bufs = b;
    return b;
}

/* --- the pointer slots ------------------------------------------------------- */

static void ArrPoint(struct Rgl *r, ULONG kind, const struct V31Arr *a, const GLvoid *p)
{
    GLcontext ctx;
    ULONG unit;

    ctx = (GLcontext) r;
    switch (kind)
    {
        case V31_VA: Hook_GLVertexPointer(ctx, a->size, a->type, a->stride, p); return;
        case V31_CA: Hook_GLColorPointer(ctx, a->size, a->type, a->stride, p); return;
        case V31_NA: Hook_GLNormalPointer(ctx, a->type, a->stride, p); return;
        case V31_IA: Hook_GLIndexPointer(ctx, a->type, a->stride, p); return;
        case V31_EA: Hook_GLEdgeFlagPointer(ctx, a->stride, p); return;
        case V31_IL: Hook_GLInterleavedArrays(ctx, a->type, a->stride, p); return;
    }
    /* a texture unit's array: set while that unit was the client's */
    unit = r->core.client_unit;
    if (unit != kind - V31_TA)
        MiniGLDispatchTable.GLClientActiveTextureARB(ctx, GL_TEXTURE0_ARB + (kind - V31_TA));
    Hook_GLTexCoordPointer(ctx, a->size, a->type, a->stride, p);
    if (unit != kind - V31_TA)
        MiniGLDispatchTable.GLClientActiveTextureARB(ctx, GL_TEXTURE0_ARB + unit);
}

static const GLvoid *ArrAddr(struct V31Ctx *v, const struct V31Arr *a)
{
    struct V31Buf *b;

    if (a->buf == 0)
        return (const GLvoid *) a->off;
    b = FindBuf(v, a->buf);
    if (b == NULL || b->data == NULL)
        return (const GLvoid *) a->off;     /* no storage: an offset, as GL leaves it */
    return (const GLvoid *) (b->data + a->off);
}

/* A pointer call while the task's slots point here */
static void ArrSet(GLcontext ctx, ULONG kind, LONG size, ULONG type, LONG stride, const GLvoid *p)
{
    struct Rgl *r;
    struct V31Ctx *v;
    struct V31Arr *a;
    struct V31Arr tmp;

    if ((r = (struct Rgl *) ctx) == NULL)
        return;
    if (kind == V31_TA)
        kind = V31_TA + r->core.client_unit;
    v = V31Of(r, FALSE);
    a = (v != NULL) ? &v->arr[kind] : &tmp;
    a->size = size;
    a->type = type;
    a->stride = stride;
    a->off = (ULONG) p;
    a->buf = (v != NULL) ? v->bind_array : 0;
    if (v != NULL)
        a->seq = ++v->seq;
    ArrPoint(r, kind, a, (v != NULL) ? ArrAddr(v, a) : p);
}

static void V31_GLVertexPointer(GLcontext c, GLint size, GLenum type, GLsizei stride, const GLvoid *p)
{
    ArrSet(c, V31_VA, size, type, stride, p);
}

static void V31_GLColorPointer(GLcontext c, GLint size, GLenum type, GLsizei stride, const GLvoid *p)
{
    ArrSet(c, V31_CA, size, type, stride, p);
}

static void V31_GLTexCoordPointer(GLcontext c, GLint size, GLenum type, GLsizei stride, const GLvoid *p)
{
    ArrSet(c, V31_TA, size, type, stride, p);
}

static void V31_GLNormalPointer(GLcontext c, GLenum type, GLsizei stride, const GLvoid *p)
{
    ArrSet(c, V31_NA, 3, type, stride, p);
}

static void V31_GLIndexPointer(GLcontext c, GLenum type, GLsizei stride, const GLvoid *p)
{
    ArrSet(c, V31_IA, 1, type, stride, p);
}

static void V31_GLEdgeFlagPointer(GLcontext c, GLsizei stride, const GLvoid *p)
{
    ArrSet(c, V31_EA, 1, 0, stride, p);
}

static void V31_GLInterleavedArrays(GLcontext c, GLenum format, GLsizei stride, const GLvoid *p)
{
    ArrSet(c, V31_IL, 0, format, stride, p);
}

/* The task's pointer slots here, from the first array buffer bound on (FALSE:
 * the task has the shared table, which no task may change) */
static BOOL Install(struct V31Ctx *v)
{
    MGLDispatchTable *t;

    if (v->table != NULL)
        return TRUE;
    t = Shell_TaskTable();
    if (t == NULL)
        return FALSE;
    t->GLVertexPointer = V31_GLVertexPointer;
    t->GLColorPointer = V31_GLColorPointer;
    t->GLTexCoordPointer = V31_GLTexCoordPointer;
    t->GLNormalPointer = V31_GLNormalPointer;
    t->GLIndexPointer = V31_GLIndexPointer;
    t->GLEdgeFlagPointer = V31_GLEdgeFlagPointer;
    t->GLInterleavedArrays = V31_GLInterleavedArrays;
    v->table = t;
    return TRUE;
}

/* The arrays pointing into buffer name, pointed again (its storage moved,
 * or went: gone = 1 makes them the program's memory at the offset, as GL's
 * binding reset to 0 leaves them), in the order they were set */
static void ArrRepoint(struct V31Ctx *v, ULONG name, ULONG gone)
{
    ULONG done, k, best;
    ULONG seq;

    done = 0;
    for (;;)
    {
        best = V31_ARRAYS;
        seq = 0xffffffffUL;
        for (k = 0; k < V31_ARRAYS; k++)
            if (v->arr[k].buf == name && v->arr[k].seq > done && v->arr[k].seq < seq)
            {
                seq = v->arr[k].seq;
                best = k;
            }
        if (best == V31_ARRAYS)
            return;
        done = seq;
        if (gone)
            v->arr[best].buf = 0;
        ArrPoint(v->r, best, &v->arr[best], ArrAddr(v, &v->arr[best]));
    }
}

/* --- the buffer slots --------------------------------------------------------- */

static struct V31Ctx *Ctx31(GLcontext context)
{
    if (context == NULL)
        return NULL;
    return V31Of((struct Rgl *) context, TRUE);
}

static void Err(struct Rgl *r, ULONG e, const char *where)
{
    Core_Error(&r->core, e);
    if (r->err_where == NULL)
    {
        r->err_where = where;
        r->err_arg = e;
    }
}

/* New bytes at a buffer's address, or the address freed: the upload cache's
 * address keys (glHint GL_RGL_STATIC_ARRAYS/INDICES, which GLBench sets) take
 * an array's bytes as promised unchanged -- a new generation forgets them
 * (as GL_FASTEST does), so the next draw reads the buffer again */
static void Changed(struct V31Ctx *v, struct V31Buf *b)
{
    v->r->core.static_gen++;
    if (b != NULL)
        b->gen++;
}

/* the buffer bound to target; NULL with the error said */
static struct V31Buf *Bound(struct V31Ctx *v, GLenum target, const char *where)
{
    ULONG name;
    struct V31Buf *b;

    if (target == GL_ARRAY_BUFFER)
        name = v->bind_array;
    else if (target == GL_ELEMENT_ARRAY_BUFFER)
        name = v->bind_element;
    else
    {
        Err(v->r, GL_INVALID_ENUM, where);
        return NULL;
    }
    b = (name != 0) ? FindBuf(v, name) : NULL;
    if (b == NULL)
        Err(v->r, GL_INVALID_OPERATION, where);
    return b;
}

void Hook_GLGenBuffers(GLcontext context, GLsizei n, GLuint *buffers)
{
    struct V31Ctx *v;
    struct V31Buf *b;
    GLsizei i;

    if ((v = Ctx31(context)) == NULL)
        return;
    if (n < 0)
    {
        Err(v->r, GL_INVALID_VALUE, "glGenBuffers");
        return;
    }
    if (buffers == NULL)
        return;
    for (i = 0; i < n; i++)
    {
        while (v->next_name == 0 || FindBuf(v, v->next_name) != NULL)
            v->next_name++;
        b = MakeBuf(v, v->next_name);
        if (b == NULL)
        {
            Err(v->r, GL_OUT_OF_MEMORY, "glGenBuffers");
            return;
        }
        buffers[i] = b->name;
        v->next_name++;
    }
}

void Hook_GLDeleteBuffers(GLcontext context, GLsizei n, const GLuint *buffers)
{
    struct V31Ctx *v;
    struct V31Buf *b;
    struct V31Buf **pp;
    GLsizei i;

    if ((v = Ctx31(context)) == NULL)
        return;
    if (n < 0)
    {
        Err(v->r, GL_INVALID_VALUE, "glDeleteBuffers");
        return;
    }
    if (buffers == NULL)
        return;
    for (i = 0; i < n; i++)
    {
        if (buffers[i] == 0)
            continue;
        for (pp = &v->bufs; *pp != NULL && (*pp)->name != buffers[i]; pp = &(*pp)->next)
            ;
        if ((b = *pp) == NULL)
            continue;
        /* GL 1.5 2.9: every binding to it in this context back to 0 */
        if (v->bind_array == b->name)
            v->bind_array = 0;
        if (v->bind_element == b->name)
        {
            v->bind_element = 0;
            Rgltab_TableReset(v->r);
        }
        Changed(v, NULL);
        if (b->data != NULL)
        {
            /* the arrays first (their records are kept, the buffer gone) */
            UBYTE *old;

            old = b->data;
            b->data = NULL;
            ArrRepoint(v, b->name, 1);
            FreeVec(old);
        }
        *pp = b->next;
        FreeVec(b);
    }
}

GLboolean Hook_GLIsBuffer(GLcontext context, GLuint buffer)
{
    struct V31Ctx *v;
    struct V31Buf *b;

    if ((v = Ctx31(context)) == NULL || buffer == 0)
        return GL_FALSE;
    b = FindBuf(v, buffer);
    return (b != NULL && b->bound_once) ? GL_TRUE : GL_FALSE;
}

void Hook_GLBindBuffer(GLcontext context, GLenum target, GLuint buffer)
{
    struct V31Ctx *v;
    struct V31Buf *b;
    ULONG was;

    if ((v = Ctx31(context)) == NULL)
        return;
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER)
    {
        Err(v->r, GL_INVALID_ENUM, "glBindBuffer");
        return;
    }
    if (buffer != 0)
    {
        if ((b = MakeBuf(v, buffer)) == NULL)
        {
            Err(v->r, GL_OUT_OF_MEMORY, "glBindBuffer");
            return;
        }
        if (!Install(v))
        {
            Err(v->r, GL_INVALID_OPERATION, "glBindBuffer (the shared table)");
            return;
        }
        b->bound_once = 1;
    }
    if (target == GL_ARRAY_BUFFER)
    {
        v->bind_array = buffer;
        return;
    }
    was = v->bind_element;
    v->bind_element = buffer;
    if ((was != 0) != (buffer != 0))
    {
        /* rgltable.c's EBO group on or off */
        Rgltab_Arm(&v->r->core);
        Rgltab_TableReset(v->r);
    }
}

static ULONG UsageOk(GLenum usage)
{
    return (usage == GL_STREAM_DRAW || usage == GL_STREAM_READ || usage == GL_STREAM_COPY
            || usage == GL_STATIC_DRAW || usage == GL_STATIC_READ || usage == GL_STATIC_COPY
            || usage == GL_DYNAMIC_DRAW || usage == GL_DYNAMIC_READ || usage == GL_DYNAMIC_COPY) ? 1UL : 0UL;
}

void Hook_GLBufferData(GLcontext context, GLenum target, GLsizeiptr size, const GLvoid *data, GLenum usage)
{
    struct V31Ctx *v;
    struct V31Buf *b;
    UBYTE *nd;
    UBYTE *old;

    if ((v = Ctx31(context)) == NULL)
        return;
    if (size < 0)
    {
        Err(v->r, GL_INVALID_VALUE, "glBufferData");
        return;
    }
    if (!UsageOk(usage))
    {
        Err(v->r, GL_INVALID_ENUM, "glBufferData");
        return;
    }
    if ((b = Bound(v, target, "glBufferData")) == NULL)
        return;
    b->mapped = 0;
    if ((ULONG) size != b->size)
    {
        nd = NULL;
        if (size > 0 && (nd = (UBYTE *) AllocVec((ULONG) size, MEMF_ANY)) == NULL)
        {
            Err(v->r, GL_OUT_OF_MEMORY, "glBufferData");
            return;
        }
        old = b->data;
        b->data = nd;
        b->size = (ULONG) size;
        ArrRepoint(v, b->name, 0);
        if (old != NULL)
            FreeVec(old);
    }
    if (data != NULL && size > 0)
        CopyMem((APTR) data, b->data, (ULONG) size);
    b->usage = usage;
    Changed(v, b);
}

void Hook_GLBufferSubData(GLcontext context, GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data)
{
    struct V31Ctx *v;
    struct V31Buf *b;

    if ((v = Ctx31(context)) == NULL)
        return;
    if ((b = Bound(v, target, "glBufferSubData")) == NULL)
        return;
    if (offset < 0 || size < 0 || (ULONG) offset + (ULONG) size > b->size)
    {
        Err(v->r, GL_INVALID_VALUE, "glBufferSubData");
        return;
    }
    if (b->mapped)
    {
        Err(v->r, GL_INVALID_OPERATION, "glBufferSubData (mapped)");
        return;
    }
    if (data != NULL && size > 0)
        CopyMem((APTR) data, b->data + offset, (ULONG) size);
    Changed(v, b);
}

void Hook_GLGetBufferParameteriv(GLcontext context, GLenum target, GLenum pname, GLint *params)
{
    struct V31Ctx *v;
    struct V31Buf *b;

    if ((v = Ctx31(context)) == NULL || params == NULL)
        return;
    if ((b = Bound(v, target, "glGetBufferParameteriv")) == NULL)
        return;
    switch (pname)
    {
        case GL_BUFFER_SIZE:    params[0] = (GLint) b->size; return;
        case GL_BUFFER_USAGE:   params[0] = (GLint) b->usage; return;
        case GL_BUFFER_ACCESS:  params[0] = (GLint) b->access; return;
        case GL_BUFFER_MAPPED:  params[0] = b->mapped ? GL_TRUE : GL_FALSE; return;
    }
    Err(v->r, GL_INVALID_ENUM, "glGetBufferParameteriv");
}

GLvoid *Hook_GLMapBuffer(GLcontext context, GLenum target, GLenum access)
{
    struct V31Ctx *v;
    struct V31Buf *b;

    if ((v = Ctx31(context)) == NULL)
        return NULL;
    if (access != GL_READ_ONLY && access != GL_WRITE_ONLY && access != GL_READ_WRITE)
    {
        Err(v->r, GL_INVALID_ENUM, "glMapBuffer");
        return NULL;
    }
    if ((b = Bound(v, target, "glMapBuffer")) == NULL)
        return NULL;
    if (b->mapped)
    {
        Err(v->r, GL_INVALID_OPERATION, "glMapBuffer (mapped)");
        return NULL;
    }
    if (b->data == NULL)
        return NULL;                        /* no storage to give */
    b->mapped = 1;
    b->access = access;
    return (GLvoid *) b->data;
}

GLboolean Hook_GLUnmapBuffer(GLcontext context, GLenum target)
{
    struct V31Ctx *v;
    struct V31Buf *b;

    if ((v = Ctx31(context)) == NULL)
        return GL_FALSE;
    if ((b = Bound(v, target, "glUnmapBuffer")) == NULL)
        return GL_FALSE;
    if (!b->mapped)
    {
        Err(v->r, GL_INVALID_OPERATION, "glUnmapBuffer (not mapped)");
        return GL_FALSE;
    }
    b->mapped = 0;
    if (b->access != GL_READ_ONLY)
        Changed(v, b);
    return GL_TRUE;
}

/* --- rgltable.c's EBO group ----------------------------------------------------- */

ULONG V31_EboBound(struct Rgl *r)
{
    struct V31Ctx *v;

    v = V31Of(r, FALSE);
    return (v != NULL && v->bind_element != 0) ? 1UL : 0UL;
}

static ULONG IndexBytes(GLenum type)
{
    return (type == GL_UNSIGNED_BYTE) ? 1UL : (type == GL_UNSIGNED_SHORT) ? 2UL
         : (type == GL_UNSIGNED_INT) ? 4UL : 0UL;
}

void V31_Ebo_GLDrawElements(GLcontext context, GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    struct V31Ctx *v;
    struct V31Buf *b;
    ULONG off;
    ULONG n;

    if (context == NULL)
        return;
    v = V31Of((struct Rgl *) context, FALSE);
    if (v == NULL || v->bind_element == 0)
    {
        Rgltab_DrawElementsNoEbo(context, mode, count, type, indices);
        return;
    }
    b = FindBuf(v, v->bind_element);
    off = (ULONG) indices;
    n = IndexBytes(type);
    if (count < 0)
    {
        Err(v->r, GL_INVALID_VALUE, "glDrawElements");
        return;
    }
    /* the indices must lie in the buffer (else the draw would read past it) */
    if (b == NULL || b->data == NULL || b->mapped || n == 0 || off + n * (ULONG) count > b->size)
    {
        Err(v->r, (n == 0) ? GL_INVALID_ENUM : GL_INVALID_OPERATION, "glDrawElements (element buffer)");
        return;
    }
    if (((struct Rgl *) context)->core.lock_count != 0 || count == 0)
    {
        /* the program's own lock holds the arrays: as it is */
        Rgltab_DrawElementsNoEbo(context, mode, count, type, b->data + off);
        return;
    }
    /* Locked for the draw: RadeonGL's fast route for indexed draws takes a
     * lock (the vertices go to the card once, in the upload cache, and the
     * indices point into them); unlocked it sends vertex after vertex
     * (GLBench 2026-12-12: geom.vbo.static 0.036 Mtri/s, the same mesh
     * locked 0.226). The range comes from the indices, kept per buffer
     * while its bytes and the draw stay the same. */
    if (!(b->r_valid && b->r_gen == b->gen && b->r_off == off && b->r_count == (ULONG) count
          && b->r_type == type))
    {
        ULONG i, lo, hi, x;
        const UBYTE *p8;
        const UWORD *p16;
        const ULONG *p32;

        lo = 0xffffffffUL;
        hi = 0;
        p8 = b->data + off;
        p16 = (const UWORD *) (const void *) p8;
        p32 = (const ULONG *) (const void *) p8;
        for (i = 0; i < (ULONG) count; i++)
        {
            x = (n == 1) ? p8[i] : (n == 2) ? p16[i] : p32[i];
            if (x < lo)
                lo = x;
            if (x > hi)
                hi = x;
        }
        b->r_min = lo;
        b->r_max = hi;
        b->r_gen = b->gen;
        b->r_off = off;
        b->r_count = (ULONG) count;
        b->r_type = type;
        b->r_valid = 1;
    }
    {
        MGLDispatchTable *t;

        t = Shell_TaskTable();
        if (t == NULL)
            t = (MGLDispatchTable *) &MiniGLDispatchTable;
        t->GLLockArrays(context, b->r_min, (GLsizei) (b->r_max - b->r_min + 1));
        Rgltab_DrawElementsNoEbo(context, mode, count, type, b->data + off);
        t->GLUnlockArrays(context);
    }
}

/* --- the context's end ----------------------------------------------------------- */

void Hook_MGLDeleteContext(GLcontext context)
{
    struct V31Ctx *v;
    struct V31Ctx **pp;
    struct V31Ctx *o;
    struct V31Buf *b;
    BOOL other;

    v = (context != NULL) ? V31Of((struct Rgl *) context, FALSE) : NULL;
    if (v != NULL)
    {
        Forbid();
        for (pp = &v31_list; *pp != NULL && *pp != v; pp = &(*pp)->next)
            ;
        if (*pp != NULL)
            *pp = v->next;
        other = FALSE;
        for (o = v31_list; o != NULL; o = o->next)
            if (o->table == v->table)
                other = TRUE;
        Permit();
        /* the task's pointer slots back to the library's, unless another of
         * its contexts still has buffers */
        if (v->table != NULL && !other && Shell_TaskTable() == v->table)
        {
            v->table->GLVertexPointer = MiniGLDispatchTable.GLVertexPointer;
            v->table->GLColorPointer = MiniGLDispatchTable.GLColorPointer;
            v->table->GLTexCoordPointer = MiniGLDispatchTable.GLTexCoordPointer;
            v->table->GLNormalPointer = MiniGLDispatchTable.GLNormalPointer;
            v->table->GLIndexPointer = MiniGLDispatchTable.GLIndexPointer;
            v->table->GLEdgeFlagPointer = MiniGLDispatchTable.GLEdgeFlagPointer;
            v->table->GLInterleavedArrays = MiniGLDispatchTable.GLInterleavedArrays;
        }
        while ((b = v->bufs) != NULL)
        {
            v->bufs = b->next;
            if (b->data != NULL)
                FreeVec(b->data);
            FreeVec(b);
        }
        FreeVec(v);
    }
    RglHook_MGLDeleteContext(context);
}

/* the buffer bindings, for glGet */
static ULONG V31BufQuery(struct Rgl *r, GLenum pname, float *v)
{
    struct V31Ctx *x;

    x = V31Of(r, FALSE);
    switch (pname)
    {
        case GL_ARRAY_BUFFER_BINDING:           v[0] = x ? (float) x->bind_array : 0.0f; return 1;
        case GL_ELEMENT_ARRAY_BUFFER_BINDING:   v[0] = x ? (float) x->bind_element : 0.0f; return 1;
        case GL_VERTEX_ARRAY_BUFFER_BINDING:    v[0] = x ? (float) x->arr[V31_VA].buf : 0.0f; return 1;
        case GL_COLOR_ARRAY_BUFFER_BINDING:     v[0] = x ? (float) x->arr[V31_CA].buf : 0.0f; return 1;
        case GL_NORMAL_ARRAY_BUFFER_BINDING:    v[0] = x ? (float) x->arr[V31_NA].buf : 0.0f; return 1;
        case GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING:
            v[0] = x ? (float) x->arr[V31_TA + r->core.client_unit].buf : 0.0f;
            return 1;
    }
    return 0;
}
