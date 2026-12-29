/*
 * rgl31.c -- minigl.library 31.0's slots 206-275 (docs/plan-v31-2026-12.md,
 * 2026-12-12). Linked behind everything (Makefile RGL31_LAST), so none of
 * this moves the code GLQuake runs; the stubs of the slots still without
 * code sit in the generated rgl_dispatch31.c, also linked last.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dosextens.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <libraries/minigl_dispatch.h>

#include "rgl_dispatch.h"
#include "rgl.h"
#include "rglint.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "sprite.h"
#include "r200reg.h"
#include "rglprog.h"
#include "texlost.h"
#include "cardflip.h"
#include "backend.h"
#include "rglport.h"
#include <proto/intuition.h>
#include "rgltable.h"
#include "rglvbo.h"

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
static ULONG V31PxQuery(struct Rgl *r, GLenum pname, float *v);     /* M7, below */
static ULONG V31FbQuery(struct Rgl *r, GLenum pname, float *v);     /* M8, below */
static ULONG VbArrQuery(struct Rgl *r, GLenum pname, float *v);     /* M9, at the end */
static void FboFreeAll(struct Rgl *r);                              /* M8, below */

/* 1: the back buffer is 2 x 2 the screen (rglss.c's Factors) */
static ULONG SpriteTwice(const struct Rgl *r)
{
    const struct Card *k;

    k = &r->rad;
    return (r->real && k->kind == CARD_KIND_SCREEN && k->show_w != 0 && k->show_h != 0
            && k->width == 2 * k->show_w && k->height == 2 * k->show_h) ? 1UL : 0UL;
}

static ULONG V31Query(struct Rgl *r, GLenum pname, float *v)
{
    ULONG n;

    /* 2026-12-13: the matrices are the core's, without the records walked
     * below (GLQuake asks the modelview's once a frame): the modelview is
     * ours only while an M9 matrix is selected, after a v31 call */
    if (pname == GL_PROJECTION_MATRIX || pname == GL_TEXTURE_MATRIX
        || (pname == GL_MODELVIEW_MATRIX && !core31_tab_used))
        return 0;
    /* M4: stencil's state, 8 bits (the buffer comes with the first stencil
     * call), the depth's 16 or 24 */
    if ((n = Core31_StencilQuery(&r->core, pname, v)) != 0)
        return n;
    if ((n = VbArrQuery(r, pname, v)) != 0)     /* M9 */
        return n;
    switch (pname)
    {
        case GL_ACCUM_RED_BITS:             /* M10: 16 bits a channel in fast RAM */
        case GL_ACCUM_GREEN_BITS:
        case GL_ACCUM_BLUE_BITS:
        case GL_ACCUM_ALPHA_BITS:
            v[0] = 16.0f;
            return 1;
        /* glDrawRangeElements: the sizes it draws best at -- a lock's
         * vertices go through in pieces anyway (rglsplit.c) */
        case GL_MAX_ELEMENTS_VERTICES:
        case GL_MAX_ELEMENTS_INDICES:
            v[0] = 65536.0f;
            return 1;
        case GL_MAX_CLIP_PLANES:                    /* M3: the TCL's six */
            v[0] = 6.0f;
            return 1;
        case GL_LOGIC_OP_MODE:
            v[0] = (float) Core31_LogicOpMode(&r->core);
            return 1;
        case GL_POINT_SPRITE_ARB:                   /* 2026-12-26 (sprite.c) */
        case GL_VERTEX_PROGRAM_POINT_SIZE_ARB:
            (void) Sprite_IsEnabled(&r->core, pname, &n);
            v[0] = (float) n;
            return 1;
        case GL_POINT_SIZE_RANGE:                   /* the program's pixels: half of the chip's */
        case GL_ALIASED_POINT_SIZE_RANGE:           /* with 2 x 2 supersampling (rglss.c) */
            v[0] = 1.0f;
            v[1] = (float) (R_MAXPOINTSIZE >> SpriteTwice(r));
            return 2;
        case GL_NUM_COMPRESSED_TEXTURE_FORMATS:     /* M5: the S3TC four */
            v[0] = 4.0f;
            return 1;
        case GL_COMPRESSED_TEXTURE_FORMATS:
            v[0] = (float) GL_COMPRESSED_RGB_S3TC_DXT1_EXT;
            v[1] = (float) GL_COMPRESSED_RGBA_S3TC_DXT1_EXT;
            v[2] = (float) GL_COMPRESSED_RGBA_S3TC_DXT3_EXT;
            v[3] = (float) GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
            return 4;
    }
    {
        ULONG n;

        if ((n = V31BufQuery(r, pname, v)) != 0)
            return n;
    }
    if ((n = V31PxQuery(r, pname, v)) != 0)
        return n;
    return V31FbQuery(r, pname, v);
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
        Cat(ext31, sizeof(ext31), " GL_ARB_texture_compression GL_EXT_texture_compression_s3tc");    /* M5 */
        Cat(ext31, sizeof(ext31), " GL_EXT_texture3D");                                             /* M6 */
        Cat(ext31, sizeof(ext31), " GL_EXT_stencil_wrap");                                          /* M4 */
        Cat(ext31, sizeof(ext31), " GL_EXT_framebuffer_object");                                    /* M8 */
        Cat(ext31, sizeof(ext31), " GL_ARB_vertex_blend GL_ARB_matrix_palette");                    /* M9 */
        Cat(ext31, sizeof(ext31), " GL_ARB_point_sprite");                                          /* sprite.c */
    }
    return (const GLubyte *) ext31;
}

static void PalChanged(struct Rgl *r, GLenum target);   /* M1b, at the end */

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
    PalChanged(r, target);              /* M1b: the textures that show it, again */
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
 * it to V31_Ebo_GLDrawElements, in front of whatever else the table needs
 * (vertex programs, polygon modes, big locks). 2026-12-29: that one and all
 * else about the draws is rglvbo.c, from the first buffer bound on. */

#define V31_VA      0
#define V31_CA      1
#define V31_NA      2
#define V31_IA      3
#define V31_EA      4
#define V31_IL      5                       /* glInterleavedArrays */
#define V31_TA      6                       /* + the client unit */
#define V31_ARRAYS  (V31_TA + CORE_UNITS)

struct V31Arr
{
    ULONG buf;                  /* the buffer it points into, 0: the program's memory */
    ULONG off;
    LONG size;
    ULONG type;                 /* glInterleavedArrays: its format */
    LONG stride;
    ULONG seq;                  /* when it was set */
};

struct V31Pal;
struct V31Tex;

/* M7: glBitmap's glyphs, each its own texture until evicted (below) */
#define V31_GLYPHS 128
struct V31Glyph
{
    const UBYTE *bits;          /* the bitmap's first row (unpack skips applied) */
    ULONG w, h, stride, how, sum;   /* its size, rows, bit order and first bit, a checksum of its bytes */
    ULONG tw, th;               /* the texture's size (0: an empty entry) */
};
/* The scratch textures' names: the top of the range, which programs hand
 * out last (glGenTextures gives the lowest free) or name themselves rarely */
#define V31_PX_NAME     (CORE_MAX_TEX - 1)
#define V31_GLYPH_NAME0 (CORE_MAX_TEX - 2)  /* glyph i: V31_GLYPH_NAME0 - i */

/* M8: framebuffer and renderbuffer objects (below) */
#define V31_FBOS 32
struct V31Rb
{
    ULONG name;                 /* 0: a free entry */
    ULONG fmt, w, h;            /* glRenderbufferStorage's; fmt 0: none yet */
    ULONG off, pitch;           /* its Z16 buffer in the heap (~0: none) */
};
struct V31Fb
{
    ULONG name;
    ULONG tex, level;           /* GL_COLOR_ATTACHMENT0's texture level (tex 0: none) */
    ULONG tex_bad;              /* ... a 1D, 3D or cube face (unsupported) */
    ULONG depth_rb;             /* GL_DEPTH_ATTACHMENT's renderbuffer */
    ULONG other;                /* anything else attached (unsupported): a colour
                                 * renderbuffer, a depth texture, stencil */
};

struct V31Ctx
{
    struct V31Ctx *next;
    struct Rgl *r;
    struct RglVbo *x;           /* the buffers (rglvbo.h), NULL: none yet */
    ULONG next_name;
    ULONG bind_array, bind_element;
    ULONG seq;
    struct V31Arr arr[V31_ARRAYS];
    MGLDispatchTable *table;    /* the task table whose pointer slots point here */
    /* M1b: palettes that live (below) */
    struct V31Pal *shared;      /* GL_SHARED_TEXTURE_PALETTE_EXT's (and GL_COLOR_TABLE's) */
    struct V31Tex *texs;        /* the paletted textures: their indices */
    MGLDispatchTable *ptable;   /* the task table whose upload slots point here */
    ULONG shared_last;          /* c->shared_pal as the textures were last expanded */
    /* M7: the raster position and the pixel path (below) */
    ULONG rp_valid;
    float rp[4];                /* window x, y, z; clip w */
    float rp_color[4];
    float zoom_x, zoom_y;
    ULONG px_tex, px_w, px_h;   /* glDrawPixels' texture and its size (0: none yet) */
    struct V31Glyph glyph[V31_GLYPHS];
    ULONG glyph_next;           /* the entry the next new glyph takes */
    /* M8 */
    struct V31Fb fb[V31_FBOS];
    struct V31Rb rb[V31_FBOS];
    ULONG fb_bound, rb_bound, fb_next, rb_next;
    /* M9: the weight and matrix index arrays (glWeightPointerARB,
     * glMatrixIndexPointerARB), the table armed */
    struct V31Arr vb_wa, vb_ma;
    ULONG vb_armed;
    ULONG tex_r;                /* TAB_R: cube maps or 3D textures were on */
};

#define TAB_VB  64UL                /* rgltable.c's groups: blending on (V31_Want, V31_Aim) */
#define TAB_R   128UL               /* ... glTexCoord2f and glMultiTexCoord2f set r to 0 */
#define TAB_VB_VP 4UL               /* ... and its TAB_VP: a vertex program runs */
#define TAB_VERTEX (1UL | TAB_R)    /* TAB_LIT, TAB_R: single vertices' slots only, no array draw's */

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
    v->rp_valid = 1;            /* GL's initial raster position: (0, 0, 0, 1), valid, colour white */
    v->rp[3] = 1.0f;
    v->rp_color[0] = v->rp_color[1] = v->rp_color[2] = v->rp_color[3] = 1.0f;
    v->zoom_x = v->zoom_y = 1.0f;
    {
        ULONG i;

        for (i = 0; i < V31_FBOS; i++)
            v->rb[i].off = 0xffffffffUL;    /* (the rest MEMF_CLEAR's zeros) */
    }
    Forbid();
    v->next = v31_list;
    v31_list = v;
    Permit();
    return v;
}

static struct V31Buf *FindBuf(struct V31Ctx *v, ULONG name)
{
    struct V31Buf *b;

    if (v->x == NULL)
        return NULL;
    for (b = v->x->hash[name & (VBO_HASH - 1)]; b != NULL && b->name != name; b = b->next)
        ;
    return b;
}

static struct V31Buf *MakeBuf(struct V31Ctx *v, ULONG name)
{
    struct V31Buf *b;
    struct V31Buf **pp;

    b = FindBuf(v, name);
    if (b != NULL)
        return b;
    if (v->x == NULL && (v->x = Vbo_Make(v->r, v)) == NULL)
        return NULL;
    b = (struct V31Buf *) AllocVec(sizeof(*b), MEMF_ANY | MEMF_CLEAR);
    if (b == NULL)
        return NULL;
    b->name = name;
    b->usage = GL_STATIC_DRAW;
    b->access = GL_READ_WRITE;
    pp = &v->x->hash[name & (VBO_HASH - 1)];
    b->next = *pp;
    *pp = b;
    return b;
}

/* --- the pointer slots ------------------------------------------------------- */

static const struct CoreArray *CoreArr(const struct Core *c, ULONG kind)
{
    return (kind == V31_VA) ? &c->va : (kind == V31_CA) ? &c->ca : (kind == V31_NA) ? &c->na
         : &c->ta[kind - V31_TA];
}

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

static __attribute__((noinline, noclone)) const GLvoid *ArrAddr(struct V31Ctx *v, const struct V31Arr *a)
{
    struct V31Buf *b;

    if (a->buf == 0)
        return (const GLvoid *) a->off;
    b = FindBuf(v, a->buf);
    if (b == NULL || b->data == NULL)
        return (const GLvoid *) a->off;     /* no storage: an offset, as GL leaves it */
    return (const GLvoid *) (b->data + a->off);
}

/* rglvbo.c's number for an array (glInterleavedArrays: the position's) */
#define FROM_KIND(kind) ((kind) >= V31_TA ? (kind) - V31_TA + 3 : (kind))

/* The core has its pointer from b (NULL: none): rglvbo.c's note. (p: what the
 * call gave; one that failed has left the old one) */
static void ArrFrom(struct RglVbo *x, ULONG kind, struct V31Buf *b, const struct V31Arr *a, const GLvoid *p)
{
    struct Core *c;
    const struct CoreArray *o;

    c = &x->r->core;
    if (kind == V31_IL)
    {
        Vbo_From(x, 0, b, 0);
        Vbo_From(x, 1, b, 0);
        Vbo_From(x, 2, b, 0);
        Vbo_From(x, 3 + c->client_unit, b, 0);
    }
    else if (kind != V31_IA && kind != V31_EA)
    {
        o = CoreArr(c, kind);
        Vbo_From(x, FROM_KIND(kind), b, (b == NULL || (o->ptr == (const UBYTE *) p && o->type == a->type
                                         && o->size == (ULONG) a->size && o->stride == (ULONG) a->stride)) ? 1UL : 0UL);
    }
}

/* The records' offsets, where rglvbo.c has moved the pointers since: before
 * anything reads them, or before its notes go */
static void ArrSettle(struct V31Ctx *v)
{
    const struct VboFrom *f;
    ULONG k;

    for (k = 0; k < V31_ARRAYS; k++)
        if (k <= V31_NA || k >= V31_TA)
        {
            f = &v->x->from[FROM_KIND(k)];
            if (f->same != NULL && f->same != VBO_ASK)
                v->arr[k].off = (ULONG) CoreArr(&v->r->core, k)->ptr - (ULONG) f->base;
        }
}

/* A pointer call while the task's slots point here, or rglvbo.c's do */
static void ArrSet(struct Rgl *r, ULONG kind, LONG size, ULONG type, LONG stride, const GLvoid *p)
{
    struct RglVbo *x;
    struct V31Ctx *v;
    struct V31Arr *a;
    struct V31Arr tmp;
    struct V31Buf *b;

    if (r == NULL)
        return;
    x = r->vbo;
    b = NULL;
    a = &tmp;                       /* (another context's of the task: it has no buffers) */
    if (x != NULL)
    {
        v = x->v;
        if (kind == V31_IL)
            ArrSettle(v);           /* (it takes the notes of arrays it leaves alone, too) */
        a = &v->arr[kind];
        a->buf = v->bind_array;
        a->seq = ++v->seq;
        b = x->ab;
    }
    a->size = size;
    a->type = type;
    a->stride = stride;
    a->off = (ULONG) p;
    if (b != NULL && b->data != NULL)
        p = (const GLvoid *) (b->data + (ULONG) p);
    ArrPoint(r, kind, a, p);
    if (x != NULL)
        ArrFrom(x, kind, b, a, p);
}

/* array k's (rglvbo.c's number) */
void V31_Pointer(struct Rgl *r, ULONG k, GLint size, GLenum type, GLsizei stride, const GLvoid *p)
{
    ArrSet(r, (k >= 3) ? k - 3 + V31_TA : k, size, type, stride, p);
}

static void V31_GLIndexPointer(GLcontext c, GLenum type, GLsizei stride, const GLvoid *p)
{
    ArrSet((struct Rgl *) c, V31_IA, 1, type, stride, p);
}

static void V31_GLEdgeFlagPointer(GLcontext c, GLsizei stride, const GLvoid *p)
{
    ArrSet((struct Rgl *) c, V31_EA, 1, 0, stride, p);
}

static void V31_GLInterleavedArrays(GLcontext c, GLenum format, GLsizei stride, const GLvoid *p)
{
    ArrSet((struct Rgl *) c, V31_IL, 0, format, stride, p);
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
    t->GLIndexPointer = V31_GLIndexPointer;
    t->GLEdgeFlagPointer = V31_GLEdgeFlagPointer;
    t->GLInterleavedArrays = V31_GLInterleavedArrays;
    v->table = t;
    Vbo_Slots(v->x, t);                 /* the other pointers' and the draws' */
    return TRUE;
}

/* The arrays pointing into buffer name, pointed again (its storage moved,
 * or went: gone = 1 makes them the program's memory at the offset, as GL's
 * binding reset to 0 leaves them), in the order they were set */
static void ArrRepoint(struct V31Ctx *v, ULONG name, ULONG gone)
{
    struct V31Arr *a;
    const GLvoid *p;
    ULONG done, k, best;
    ULONG seq;

    ArrSettle(v);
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
        a = &v->arr[best];
        if (gone)
            a->buf = 0;
        p = ArrAddr(v, a);
        ArrPoint(v->r, best, a, p);
        ArrFrom(v->x, best, (a->buf != 0) ? FindBuf(v, a->buf) : NULL, a, p);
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
 * address keys under the program's own hints (glHint GL_RGL_STATIC_ARRAYS and
 * _INDICES) take an array's bytes as promised unchanged -- a new generation
 * forgets them (as GL_FASTEST does), so the next draw reads the buffer again.
 * The buffers' own generations are rglvbo.c's */
static void Changed(struct V31Ctx *v)
{
    v->r->core.static_gen++;
    v->r->core.lk_valid = 0;            /* and in a lock of the program's */
}

/* the buffer bound to target; NULL with the error said. (Not cloned, as
 * ArrAddr: a clone's place is the object's end, in front of others) */
static __attribute__((noinline, noclone)) struct V31Buf *Bound(struct V31Ctx *v, GLenum target, const char *where)
{
    struct V31Buf *b;

    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER)
    {
        Err(v->r, GL_INVALID_ENUM, where);
        return NULL;
    }
    b = (v->x == NULL) ? NULL : (target == GL_ARRAY_BUFFER) ? v->x->ab : v->x->eb;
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
    struct RglVbo *x;
    GLsizei i;
    ULONG k;

    if ((v = Ctx31(context)) == NULL)
        return;
    if (n < 0)
    {
        Err(v->r, GL_INVALID_VALUE, "glDeleteBuffers");
        return;
    }
    if (buffers == NULL || (x = v->x) == NULL)
        return;
    for (i = 0; i < n; i++)
    {
        if (buffers[i] == 0)
            continue;
        for (pp = &x->hash[buffers[i] & (VBO_HASH - 1)]; *pp != NULL && (*pp)->name != buffers[i];
             pp = &(*pp)->next)
            ;
        if ((b = *pp) == NULL)
            continue;
        /* GL 1.5 2.9: every binding to it in this context back to 0 */
        if (x->ab == b)
        {
            v->bind_array = 0;
            x->ab = NULL;
        }
        if (x->eb == b)
        {
            v->bind_element = 0;
            x->eb = NULL;
        }
        Changed(v);
        Vbo_Storage(x, b);
        if (b->data != NULL)
        {
            /* the arrays first (their records are kept, the buffer gone) */
            UBYTE *old;

            old = b->data;
            b->data = NULL;
            ArrRepoint(v, b->name, 1);
            b->data = old;
        }
        for (k = 0; k < VBO_KINDS; k++)
            if (x->from[k].b == b)
                Vbo_From(x, k, NULL, 0);
        *pp = b->next;
        Vbo_FreeBuf(x, b);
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

    if ((v = (context != NULL && ((struct Rgl *) context)->vbo != NULL) ? ((struct Rgl *) context)->vbo->v
                                                                        : Ctx31(context)) == NULL)
        return;
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER)
    {
        Err(v->r, GL_INVALID_ENUM, "glBindBuffer");
        return;
    }
    b = NULL;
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
    /* (rgltable.c's EBO group needs no word: V31_Want) */
    if (target == GL_ARRAY_BUFFER)
        v->bind_array = buffer;
    else
        v->bind_element = buffer;
    if (v->x == NULL)
        return;                         /* 0 bound, no buffer yet */
    if (target == GL_ARRAY_BUFFER)
        v->x->ab = b;
    else
        v->x->eb = b;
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
    if (b->mapped)
    {
        b->mapped = 0;
        Changed(v);                     /* (the program may have written, and no memory be left below) */
        Vbo_Written(v->x, b);
    }
    if ((ULONG) size != b->size)
    {
        nd = NULL;
        if (size > 0 && (nd = (UBYTE *) AllocVec((ULONG) size, MEMF_ANY)) == NULL)
        {
            Err(v->r, GL_OUT_OF_MEMORY, "glBufferData");
            return;
        }
        old = b->data;
        Vbo_Storage(v->x, b);
        b->data = nd;
        b->size = (ULONG) size;
        ArrRepoint(v, b->name, 0);
        if (old != NULL)
            FreeVec(old);
    }
    if (data != NULL && size > 0)
        CopyMem((APTR) data, b->data, (ULONG) size);
    b->usage = usage;
    Changed(v);
    Vbo_Written(v->x, b);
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
    Changed(v);
    Vbo_Written(v->x, b);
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
    Vbo_State(v->x, b);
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
    {
        Changed(v);
        Vbo_Written(v->x, b);
    }
    else
        Vbo_State(v->x, b);
    return GL_TRUE;
}

/* --- rgltable.c's EBO group ----------------------------------------------------- */

/* rgltable.c's groups for r: TAB_EBO (16) from the first buffer bound on,
 * TAB_X31 (32) while the logic op, the stipple or a clip plane is on */
ULONG V31_Want(struct Rgl *r)
{
    struct V31Ctx *v;

    if (!core31_tab_used)
        return 0;                       /* 2026-12-13: nothing of it used yet (core31.h) */
    v = V31Of(r, FALSE);
    return ((v != NULL && v->table != NULL) ? 16UL : 0UL)
         | (Core31_Active(&r->core) ? 32UL : 0UL)     /* (palettes: the glEnable watch, 2026-12-13) */
         | (Core31_VbOn(&r->core) ? TAB_VB : 0UL)          /* M9 */
         | ((v != NULL && v->tex_r) ? TAB_R : 0UL);
}

static void PalPrep(struct Rgl *r);     /* M1b, below */

/* mode: what the draw is about to draw (sprite.c treats points on their own) */
void V31_Prep(struct Rgl *r, ULONG mode)
{
    if (r == NULL)
        return;
    PalPrep(r);                         /* the shared palette switched: the textures again */
    Sprite_Sync(&r->core);
    (void) Core31_Prep(&r->core);
    Sprite_Points(&r->core, mode);
}

void V31_Post(struct Rgl *r)
{
    if (r == NULL)
        return;
    Sprite_Post(&r->core);
    Core31_Post(&r->core);              /* M4: the Z16 registers back after a Z24S8 draw */
}

static ULONG IndexBytes(GLenum type)
{
    return (type == GL_UNSIGNED_BYTE) ? 1UL : (type == GL_UNSIGNED_SHORT) ? 2UL
         : (type == GL_UNSIGNED_INT) ? 4UL : 0UL;
}

static void AimOurs(MGLDispatchTable *t, ULONG want);

/* V31_Aim's: the draws from buffers in the table (rglvbo.c), then blending's
 * in front of them */
static __attribute__((noinline)) void AimDraws(MGLDispatchTable *t, ULONG want)
{
    Vbo_Aim(t);
    AimOurs(t, want);
}

/* the place of the draw that went to rglvbo.c (and in two more below, where
 * finding a buffer got shorter): what follows stays in its cache sets */
CORE_FILL(V31_Fill0, 2)

static void PalFree(struct V31Ctx *v);  /* M1b, below */

/* --- the context's end ----------------------------------------------------------- */

extern struct IntuitionBase *IntuitionBase;
static ULONG VbEnvNum(const char *name, ULONG def);      /* (M9, below) */

/* --- Textures lost with their heap: tell the user (2026-12-24) --------------------
 * As rglread.c's requester for textures that did not fit, in its place: for
 * a program that did not load all of them again (texlost.c). */

ULONG Rgl_TexLost(struct Core *c, ULONG *back)
{
    *back = ((struct Rgl *) c)->tex_back;   /* the core is its first field */
    return ((struct Rgl *) c)->tex_lost;
}

/* The public port's word for RadeonStat: a bit for each context of the
 * port's list with textures lost and not loaded again. The list is
 * rglport.c's (Snapshot), which keeps its bytes: rgl_list's newest ones,
 * oldest first. */
static void PortLost(void)
{
    struct RglPort *p;
    struct Rgl *r;
    ULONG n;
    ULONG lost;

    Forbid();
    p = (struct RglPort *) FindPort((STRPTR) RGLPORT_NAME);
    if (p != NULL && p->rp_IdString == Back_IdString)       /* ours, not a second copy's */
    {
        n = 0;
        for (r = rgl_list; r != NULL && n < RGLPORT_MAXCTX; r = r->next)
            n++;
        lost = 0;
        for (r = rgl_list; r != NULL && n > 0; r = r->next)
        {
            n--;
            if (r->tex_lost != r->tex_back)
                lost |= 1UL << n;
        }
        p->rp_Lost = (UWORD) lost;
    }
    Permit();
}

/* The requester's text, before the context goes; FALSE: nothing to say */
static BOOL LostText(struct Rgl *context, char *msg, ULONG len)
{
    struct Rgl *r;
    char d[12];
    ULONG n;
    ULONG k;

    Forbid();                               /* only a context of the list */
    for (r = rgl_list; r != NULL && r != context; r = r->next)
        ;
    Permit();
    if (r == NULL || r->tex_lost == r->tex_back || VbEnvNum("RadeonGLVramRequester", 1) == 0)
        return FALSE;
    n = r->tex_lost - r->tex_back;
    k = sizeof(d) - 1;
    d[k] = 0;
    do
    {
        d[--k] = (char) ('0' + n % 10);
        n /= 10;
    } while (n != 0);
    msg[0] = 0;
    Cat(msg, len, r->prio_name[0] != 0 ? r->prio_name : "A program");
    Cat(msg, len, " lost textures: another screen or program\nneeded the card's memory, and ");
    Cat(msg, len, &d[k]);
    Cat(msg, len, r->tex_lost - r->tex_back == 1 ? " texture had\nno copy in fast RAM. It was"
                                                 : " textures had\nno copy in fast RAM. They were");
    Cat(msg, len, " grey from then on.\n\nTo prevent this, set Save fast RAM to Safe parts\n"
                  "in RadeonGL Preferences (RadeonGLNoMemory 3).");
    return TRUE;
}

static void AutoBack(void);

void Hook_MGLDeleteContext(GLcontext context)
{
    struct V31Ctx *v;
    struct EasyStruct es;
    char msg[320];
    BOOL tell;
    struct V31Ctx **pp;
    struct V31Ctx *o;
    BOOL other;

    tell = LostText((struct Rgl *) context, msg, sizeof(msg));
    if (context != NULL)
    {
        FboFreeAll((struct Rgl *) context);             /* M8's renderbuffers, the window target back */
        Core31_Free(&((struct Rgl *) context)->core);   /* M3's state (core31.c) */
    }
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
        PalFree(v);
        if (v->x != NULL)
            Vbo_Free(v->x);
        FreeVec(v);
    }
    RglHook_MGLDeleteContext(context);
    Vbo_Again();                            /* (rgltable.c has aimed the table) */
    AutoBack();                             /* glDrawElements without a lock, for the next one */
    PortLost();                             /* the port's list has moved up */
    if (tell)                               /* its screen has gone */
    {
        es.es_StructSize = sizeof(es);
        es.es_Flags = 0;
        es.es_Title = (UBYTE *) "RadeonGL";
        es.es_TextFormat = (UBYTE *) "%s";
        es.es_GadgetFormat = (UBYTE *) "OK";
        (void) EasyRequest(NULL, &es, NULL, (ULONG) msg);
    }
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

/* --- M3: the logic op, the polygon stipple, user clip planes (core31.c) ---------
 * A visible effect of any of them needs one of these calls (the defaults --
 * GL_COPY, every pixel, the plane 0 0 0 0 -- change nothing): each arms the
 * context's table, so the caps' glEnable (core31.c, through glEnable's
 * unknown-cap path) finds rgltable.c's Sync to tell. */
static void Arm31(struct Rgl *r)
{
    Rgltab_Arm(&r->core);
    Rgltab_TableReset(r);
}

static void PalPrep(struct Rgl *r);

/* 2026-12-13: glEnable / glDisable (MGLSetState) watched in the task's table from its first
 * glLogicOp, glPolygonStipple or palette on. state.c keeps these caps
 * without a word, so the X31 group stayed on for every later draw (GLBench
 * state.enable after fill.logicop: 13.8 -> 9.55 Kcall/s). Now the group is on
 * only while one of them is (Core31_Active), and the shared palette's switch
 * re-expands at the switch, not at every draw. GLQuake never arms it. */
static void V31_Watch(GLcontext context, GLenum cap)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    if (cap == GL_COLOR_LOGIC_OP || cap == GL_POLYGON_STIPPLE)
        Rgltab_TableReset(r);
    else if (cap == GL_SHARED_TEXTURE_PALETTE_EXT)
        PalPrep(r);
}

static void V31_MGLSetState(GLcontext context, GLenum cap, GLboolean state)
{
    MiniGLDispatchTable.MGLSetState(context, cap, state);
    V31_Watch(context, cap);
}

static void EnWatch(struct Rgl *r)
{
    MGLDispatchTable *t;

    (void) r;
    if ((t = Shell_TaskTable()) != NULL)
    {
        t->MGLSetState = V31_MGLSetState;       /* glEnable and glDisable */
    }
}

void Hook_GLLogicOp(GLcontext context, GLenum opcode)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_LogicOp(&r->core, opcode);
    NOTE31(r, "glLogicOp", opcode);
    EnWatch(r);
    Arm31(r);
}

void Hook_GLPolygonStipple(GLcontext context, const GLubyte *mask)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_PolygonStipple(&r->core, (const UBYTE *) mask);
    NOTE31(r, "glPolygonStipple", 0);
    EnWatch(r);
    Arm31(r);
}

void Hook_GLGetPolygonStipple(GLcontext context, GLubyte *mask)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_GetPolygonStipple(&r->core, (UBYTE *) mask);
    NOTE31(r, "glGetPolygonStipple", 0);
}

void Hook_GLClipPlane(GLcontext context, GLenum plane, const GLdouble *equation)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_ClipPlane(&r->core, plane, (const double *) equation);
    NOTE31(r, "glClipPlane", plane);
    Arm31(r);
}

void Hook_GLGetClipPlane(GLcontext context, GLenum plane, GLdouble *equation)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_GetClipPlane(&r->core, plane, (double *) equation);
    NOTE31(r, "glGetClipPlane", plane);
}

/* --- M1b: palettes that live ------------------------------------------------------
 * 29.1 (and RadeonGL 0.61, and 31.0) keep one palette a context and expand
 * an index image into colours at its upload, keeping no indices: a palette
 * changed later reaches no texture, and a texture has no palette of its own
 * (GLBench tex.palette.live, tex.format.paletted.own). EXT_paletted_texture
 * wants each texture's own palette (glColorTable(GL_TEXTURE_2D) while it is
 * bound), the shared one while GL_SHARED_TEXTURE_PALETTE_EXT is enabled, and
 * the colours looked up when the texture is drawn.
 *
 * The R200 has no paletted format (Mesa r200_tex.h), so the indices are
 * kept here, a byte a texel, and expanded again -- through the library's own
 * upload, which waits until the card no longer reads the old texels -- when
 * the palette a texture shows changes: its own one, the shared one while
 * shared, or the shared switch (seen at the next draw: glEnable keeps that
 * cap without a word, so the draws come through V31_Prep while palettes
 * are in use). A texture without a palette of its own keeps the colours of
 * its upload when the context's palette changes later, as on 0.61 (29.1's
 * programs set one palette and upload; nothing of theirs changes).
 *
 * The task's glTexImage2D, glTexSubImage2D and glDeleteTextures slots point
 * here from its first glColorTable on: a program without palettes (GLQuake)
 * runs exactly the code it ran. */

struct V31Pal
{
    ULONG size, base;
    UBYTE e[256 * 4];           /* R, G, B, A as compat.c keeps c->pal */
};

struct V31Lev
{
    ULONG w, h;
    UBYTE *idx;                 /* w * h indices, tight rows; NULL: not an index level */
};

struct V31Tex
{
    struct V31Tex *next;
    ULONG name;
    struct V31Pal *own;         /* glColorTable(GL_TEXTURE_2D) while bound, or NULL */
    struct V31Pal *upl;         /* without one: the context's palette at its upload (0.61's colours) */
    struct V31Lev lev[CORE_MAX_LEVELS];
};

static struct V31Tex *PalTex(struct V31Ctx *v, ULONG name, BOOL make)
{
    struct V31Tex *t;

    for (t = v->texs; t != NULL && t->name != name; t = t->next)
        ;
    if (t != NULL || !make || name == 0)
        return t;
    t = (struct V31Tex *) AllocVec(sizeof(*t), MEMF_ANY | MEMF_CLEAR);
    if (t == NULL)
        return NULL;
    t->name = name;
    t->next = v->texs;
    v->texs = t;
    return t;
}

static void PalTexFree(struct V31Tex *t)
{
    ULONG l;

    for (l = 0; l < CORE_MAX_LEVELS; l++)
        if (t->lev[l].idx != NULL)
            FreeVec(t->lev[l].idx);
    if (t->own != NULL)
        FreeVec(t->own);
    if (t->upl != NULL)
        FreeVec(t->upl);
    FreeVec(t);
}

static void PalFree(struct V31Ctx *v)
{
    struct V31Tex *t;

    while ((t = v->texs) != NULL)
    {
        v->texs = t->next;
        PalTexFree(t);
    }
    if (v->shared != NULL)
        FreeVec(v->shared);
    v->shared = NULL;
    if (v->ptable != NULL && Shell_TaskTable() == v->ptable)
    {
        v->ptable->GLTexImage2D = MiniGLDispatchTable.GLTexImage2D;
        v->ptable->GLTexSubImage2D = MiniGLDispatchTable.GLTexSubImage2D;
        v->ptable->GLDeleteTextures = MiniGLDispatchTable.GLDeleteTextures;
    }
    v->ptable = NULL;
}

/* the context's palette (compat.c's) into p */
static struct V31Pal *PalCopy(struct Core *c, struct V31Pal *p)
{
    if (p == NULL && (p = (struct V31Pal *) AllocVec(sizeof(*p), MEMF_ANY | MEMF_CLEAR)) == NULL)
        return NULL;
    p->size = c->pal_size;
    p->base = c->pal_base;
    if (c->pal != NULL)
        CopyMem(c->pal, p->e, 256 * 4);
    return p;
}

/* the palette texture t shows now: NULL for the context's as it stands */
static struct V31Pal *PalOf(struct V31Ctx *v, struct V31Tex *t)
{
    if (v->r->core.shared_pal && v->shared != NULL)
        return v->shared;
    return (t->own != NULL) ? t->own : t->upl;
}

/* Where an index image's rows start, as the unpack state lays them out
 * (GL 1.1 3.6.1: row length, skips, alignment) */
static const UBYTE *PalSrc(struct Core *c, const UBYTE *pixels, ULONG w, ULONG *stride)
{
    ULONG rl, a;

    rl = c->unpack_row ? c->unpack_row : w;
    a = c->unpack_align ? c->unpack_align : 1;
    *stride = (rl + a - 1) & ~(a - 1);
    return pixels + c->unpack_skip_rows * *stride + c->unpack_skip_px;
}

/* One level of t again, through the library's own glTexSubImage2D with the
 * palette it shows in the context's place for the call */
static void PalExpand(struct V31Ctx *v, struct V31Tex *t, ULONG l)
{
    struct Core *c;
    GLcontext ctx;
    struct V31Pal *p;
    struct V31Pal save;
    struct CoreStore u;
    ULONG bound;

    c = &v->r->core;
    ctx = (GLcontext) v->r;
    if (t->lev[l].idx == NULL || c->pal == NULL)
        return;
    p = PalOf(v, t);
    if (p == NULL)
        return;                         /* the colours of its upload stay (0.61's way) */
    bound = c->x_route ? c->bound_2d[c->active_unit] : c->bound[c->active_unit];
    (void) PalCopy(c, &save);
    c->pal_size = p->size;
    c->pal_base = p->base;
    CopyMem(p->e, c->pal, 256 * 4);
    if (bound != t->name)
        MiniGLDispatchTable.GLBindTexture(ctx, GL_TEXTURE_2D, t->name);
    Core31_StorePlain(c, &u);
    MiniGLDispatchTable.GLTexSubImage2D(ctx, GL_TEXTURE_2D, (GLint) l, 0, 0, (GLsizei) t->lev[l].w,
                                        (GLsizei) t->lev[l].h, GL_COLOR_INDEX, GL_UNSIGNED_BYTE,
                                        t->lev[l].idx);
    Core31_StoreBack(c, &u);
    /* the units that draw it take TXOFFSET again at the next draw: writing it
     * drops the R200's texel cache (ATI's __R200FlushTexelCache), which a
     * glTexSubImage2D alone leaves holding the old colours (GLBench
     * tex.palette.live, 2026-12-12: the draw after the change showed them) */
    {
        ULONG k;

        for (k = 0; k < CORE_UNITS; k++)
            if (c->bound[k] == t->name || c->bound_2d[k] == t->name)
            {
                DIRTY_UNIT(c, k);
                c->hw_tex[k][6] = 0xffffffffUL;
            }
    }
    if (bound != t->name)
        MiniGLDispatchTable.GLBindTexture(ctx, GL_TEXTURE_2D, bound);
    c->pal_size = save.size;
    c->pal_base = save.base;
    CopyMem(save.e, c->pal, 256 * 4);
}

static void PalExpandTex(struct V31Ctx *v, struct V31Tex *t)
{
    ULONG l;

    for (l = 0; l < CORE_MAX_LEVELS; l++)
        if (t->lev[l].idx != NULL)
            PalExpand(v, t, l);
}

static void PalExpandAll(struct V31Ctx *v)
{
    struct V31Tex *t;

    for (t = v->texs; t != NULL; t = t->next)
        PalExpandTex(v, t);
}

/* An upload of the task (glTexImage2D): an index image keeps its indices */
static void V31_GLTexImage2D(GLcontext context, GLenum target, GLint level, GLint internal, GLsizei w,
                             GLsizei h, GLint border, GLenum format, GLenum type, const GLvoid *pixels)
{
    struct V31Ctx *v;
    struct Core *c;
    struct V31Tex *t;
    struct V31Pal *p;
    struct V31Pal save;
    ULONG name, stride, y;
    const UBYTE *src;
    BOOL swap;

    if (context == NULL)
        return;
    c = &((struct Rgl *) context)->core;
    v = V31Of((struct Rgl *) context, FALSE);
    name = c->x_route ? c->bound_2d[c->active_unit] : c->bound[c->active_unit];
    t = (v != NULL && target == GL_TEXTURE_2D) ? PalTex(v, name, FALSE) : NULL;
    if (v == NULL || target != GL_TEXTURE_2D || level < 0 || level >= CORE_MAX_LEVELS
        || format != GL_COLOR_INDEX || type != GL_UNSIGNED_BYTE || pixels == NULL || w <= 0 || h <= 0)
    {
        /* no index image to keep: what this level held goes */
        if (t != NULL && level >= 0 && level < CORE_MAX_LEVELS && t->lev[level].idx != NULL)
        {
            FreeVec(t->lev[level].idx);
            t->lev[level].idx = NULL;
        }
        MiniGLDispatchTable.GLTexImage2D(context, target, level, internal, w, h, border, format, type, pixels);
        return;
    }
    if (t == NULL)
        t = PalTex(v, name, TRUE);
    if (t != NULL)
    {
        if (t->own == NULL)
            t->upl = PalCopy(c, t->upl);    /* the palette it was made with */
        if (t->lev[level].idx != NULL)
            FreeVec(t->lev[level].idx);
        t->lev[level].idx = (UBYTE *) AllocVec((ULONG) w * (ULONG) h, MEMF_ANY);
        if (t->lev[level].idx != NULL)
        {
            t->lev[level].w = (ULONG) w;
            t->lev[level].h = (ULONG) h;
            src = PalSrc(c, (const UBYTE *) pixels, (ULONG) w, &stride);
            for (y = 0; y < (ULONG) h; y++)
                CopyMem((APTR) (src + y * stride), t->lev[level].idx + y * (ULONG) w, (ULONG) w);
        }
    }
    /* expanded through the palette it shows (the context's if none) */
    p = (t != NULL) ? PalOf(v, t) : NULL;
    swap = (p != NULL && c->pal != NULL);
    if (swap)
    {
        (void) PalCopy(c, &save);
        c->pal_size = p->size;
        c->pal_base = p->base;
        CopyMem(p->e, c->pal, 256 * 4);
    }
    MiniGLDispatchTable.GLTexImage2D(context, target, level, internal, w, h, border, format, type, pixels);
    if (swap)
    {
        c->pal_size = save.size;
        c->pal_base = save.base;
        CopyMem(save.e, c->pal, 256 * 4);
    }
}

static void V31_GLTexSubImage2D(GLcontext context, GLenum target, GLint level, GLint x, GLint y, GLsizei w,
                                GLsizei h, GLenum format, GLenum type, const GLvoid *pixels)
{
    struct V31Ctx *v;
    struct Core *c;
    struct V31Tex *t;
    struct V31Lev *L;
    const UBYTE *src;
    ULONG name, stride, k;

    if (context == NULL)
        return;
    c = &((struct Rgl *) context)->core;
    v = V31Of((struct Rgl *) context, FALSE);
    name = c->x_route ? c->bound_2d[c->active_unit] : c->bound[c->active_unit];
    t = (v != NULL && target == GL_TEXTURE_2D) ? PalTex(v, name, FALSE) : NULL;
    if (t == NULL || level < 0 || level >= CORE_MAX_LEVELS || (L = &t->lev[level])->idx == NULL)
    {
        MiniGLDispatchTable.GLTexSubImage2D(context, target, level, x, y, w, h, format, type, pixels);
        return;
    }
    if (format != GL_COLOR_INDEX || type != GL_UNSIGNED_BYTE || pixels == NULL || x < 0 || y < 0 || w < 0
        || h < 0 || (ULONG) (x + w) > L->w || (ULONG) (y + h) > L->h)
    {
        /* colours into an index level (or an error): it is not one any more */
        if (format != GL_COLOR_INDEX)
        {
            FreeVec(L->idx);
            L->idx = NULL;
        }
        MiniGLDispatchTable.GLTexSubImage2D(context, target, level, x, y, w, h, format, type, pixels);
        return;
    }
    src = PalSrc(c, (const UBYTE *) pixels, (ULONG) w, &stride);
    for (k = 0; k < (ULONG) h; k++)
        CopyMem((APTR) (src + k * stride), L->idx + ((ULONG) y + k) * L->w + (ULONG) x, (ULONG) w);
    /* the whole level again through its palette (a sub-image would need the
     * palette swap too: one path) */
    PalExpand(v, t, (ULONG) level);
    if (PalOf(v, t) == NULL)
        MiniGLDispatchTable.GLTexSubImage2D(context, target, level, x, y, w, h, format, type, pixels);
}

static void V31_GLDeleteTextures(GLcontext context, GLsizei n, const GLuint *textures)
{
    struct V31Ctx *v;
    struct V31Tex **pp;
    struct V31Tex *t;
    GLsizei i;

    v = (context != NULL) ? V31Of((struct Rgl *) context, FALSE) : NULL;
    if (v != NULL && textures != NULL)
        for (i = 0; i < n; i++)
        {
            for (pp = &v->texs; *pp != NULL && (*pp)->name != textures[i]; pp = &(*pp)->next)
                ;
            if ((t = *pp) != NULL)
            {
                *pp = t->next;
                PalTexFree(t);
            }
        }
    MiniGLDispatchTable.GLDeleteTextures(context, n, textures);
}

/* glColorTable: the context's palette as 29.1 keeps it, and the texture's
 * own (GL_TEXTURE_2D) or the shared one; the textures that show it, again */
void Hook_GLColorTable(GLcontext context, GLenum target, GLenum internalformat, GLint width,
                       GLenum format, GLenum type, GLvoid *data)
{
    struct Rgl *r;
    struct V31Ctx *v;
    MGLDispatchTable *tab;

    RglHook_GLColorTable(context, target, internalformat, width, format, type, data);
    /* (not r->core.error: GL's errors wait for glGetError, an older one
     * would stop this; a refused call left the palette as it was) */
    if ((r = (struct Rgl *) context) == NULL || r->core.pal == NULL)
        return;
    if ((v = V31Of(r, TRUE)) == NULL)
        return;
    if (v->ptable == NULL && (tab = Shell_TaskTable()) != NULL)
    {
        tab->GLTexImage2D = V31_GLTexImage2D;
        tab->GLTexSubImage2D = V31_GLTexSubImage2D;
        tab->GLDeleteTextures = V31_GLDeleteTextures;
        v->ptable = tab;
        v->shared_last = r->core.shared_pal;
        EnWatch(r);                     /* the shared switch: at glEnable (2026-12-13) */
    }
    PalChanged(r, target);
}

/* A palette changed (glColorTable, glColorSubTable): keep the copy and
 * expand what shows it */
static void PalChanged(struct Rgl *r, GLenum target)
{
    struct V31Ctx *v;
    struct V31Tex *t;
    struct Core *c;
    ULONG name;

    c = &r->core;
    v = V31Of(r, FALSE);
    if (v == NULL || v->ptable == NULL || c->pal == NULL)
        return;
    if (target == GL_TEXTURE_2D)
    {
        name = c->x_route ? c->bound_2d[c->active_unit] : c->bound[c->active_unit];
        if ((t = PalTex(v, name, TRUE)) == NULL)
            return;
        t->own = PalCopy(c, t->own);
        if (!(c->shared_pal && v->shared != NULL))
            PalExpandTex(v, t);
        return;
    }
    if (target == GL_SHARED_TEXTURE_PALETTE_EXT || target == GL_COLOR_TABLE)
    {
        v->shared = PalCopy(c, v->shared);
        if (c->shared_pal)
            PalExpandAll(v);
        v->shared_last = c->shared_pal;
    }
}

/* At a draw: GL_SHARED_TEXTURE_PALETTE_EXT switched since the textures were
 * expanded */
static void PalPrep(struct Rgl *r)
{
    struct V31Ctx *v;

    v = V31Of(r, FALSE);
    if (v == NULL || v->ptable == NULL || v->shared_last == r->core.shared_pal)
        return;
    v->shared_last = r->core.shared_pal;
    if (v->shared != NULL)
        PalExpandAll(v);
}

/* --- A lost texture heap (2026-12-24: texlost.c, cardmem.c) ------------------------ *
 * The hooks that load texels go around the call: Core_TexLoadBegin, the
 * call, LoadEnd. Nothing lost: a test or two an upload. */
#define LEVEL(l) (((ULONG) (l) < CORE_MAX_LEVELS) ? 1UL << (l) : 0UL)

static void LoadEnd(struct Rgl *r, const struct CoreTexLoad *s, GLenum target, ULONG levels, ULONG several)
{
    if (r->core.tex_loss != 0 && Core_TexLoadEnd(&r->core, s, target, levels, several))
    {
        r->tex_back++;
        if (r->tex_back == r->tex_lost)
            PortLost();
    }
}

/* the level a sub-image loads whole, as a mask; 0: a part, or nothing */
static ULONG SubLevels(struct Rgl *r, GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w,
                       GLsizei h, GLsizei d, const GLvoid *pixels)
{
    return (pixels != NULL && Core_TexWhole(&r->core, target, level, x, y, z, w, h, d)) ? LEVEL(level) : 0UL;
}

/* cardmem.c: the texture heap is gone; another: a grey one is in its place.
 * The glyphs glBitmap keeps as textures are drawn anew from their bits. */
void Rgl_HeapLoss(struct Core *c, BOOL another)
{
    struct Rgl *r;
    struct V31Ctx *v;
    ULONG k;

    r = (struct Rgl *) c;                   /* the core is its first field */
    k = another ? Core_TexLose(c) : Core_TexGone(c);
    r->tex_lost += k;
    if (k != 0)
        PortLost();
    if ((v = V31Of(r, FALSE)) != NULL)
        for (k = 0; k < V31_GLYPHS; k++)
            v->glyph[k].tw = 0;
}

/* --- The program's image where the unpack state would not reach it ---------------- *
 * texture.c takes GL_BGRA with GL_UNSIGNED_INT_8_8_8_8_REV as it lies, in
 * rows of w pixels: up to 0.76 a row length, skips or GL_UNPACK_SWAP_BYTES
 * did nothing to it. tex13.c does not swap MiniGL's two 16-bit layouts, which
 * matters to 3D textures alone (compat.c swaps the others). Those are laid
 * out here first, and the pixel store is plain for the call. */
struct OwnRows
{
    struct CoreStore st;
    UBYTE *rows;
    ULONG size;
};

/* 0: nothing of that, go on; 1: o->rows instead, then RowsEnd; 2: no memory,
 * said. d: a 3D image's slices, 0 for a 2D one. Asked while the unpack
 * state is not GL's default. */
static ULONG RowsBegin(struct Core *c, struct OwnRows *o, LONG w, LONG h, LONG d, GLenum format, GLenum type,
                       const GLvoid *pixels)
{
    ULONG bpp;

    if (d != 0)
        bpp = (c->unpack_swap
               && (format == MGL_UNSIGNED_SHORT_4_4_4_4 || type == MGL_UNSIGNED_SHORT_4_4_4_4
                   || format == MGL_UNSIGNED_SHORT_5_6_5 || type == MGL_UNSIGNED_SHORT_5_6_5)) ? 2 : 0;
    else
        bpp = (format == GL_BGRA && type == GL_UNSIGNED_INT_8_8_8_8_REV) ? 4 : 0;
    if (bpp == 0 || pixels == NULL || IN_BEGIN(c) || w < 1 || h < 1 || w > CORE_MAX_TEXSIZE
        || h > CORE_MAX_TEXSIZE || d < 0 || d > CORE31_MAX_3D)
        return 0;                           /* (an error: said behind) */
    if (c->unpack_swap == 0 && c->unpack_skip_px == 0 && c->unpack_skip_rows == 0
        && (c->unpack_row == 0 || c->unpack_row == (ULONG) w)
        && (c->unpack_align <= 4 || ((ULONG) w * 4) % c->unpack_align == 0))
        return 0;                           /* as it is read: no copy (alignment 1, a game's frame) */
    if ((o->rows = Core31_Rows(c, (ULONG) w, (ULONG) (d != 0 ? h * d : h), bpp, bpp, 1, pixels, &o->size)) == NULL)
    {
        Core_Error(c, GL_OUT_OF_MEMORY);
        return 2;
    }
    Core31_StorePlain(c, &o->st);
    if (bpp == 4)
    {
        c->unpack_align = 4;                /* GL's default: the same rows */
        c->unpack_plain = 1;
    }
    return 1;
}

static void RowsEnd(struct Core *c, struct OwnRows *o)
{
    Core31_StoreBack(c, &o->st);
    c->env.free(c->env.env, o->rows, o->size);
}

/* --- The texel cache after a 2D sub-image (core31.c's Core31_SubImaged) ----------- *
 * rgl.c's and rglread.c's hooks renamed alone: their objects keep their bytes and
 * GLQuake's hot code its place; the slots point here, linked behind everything. */
void Hook_GLTexSubImage2D(GLcontext context, GLenum target, GLint level, GLint xoffset, GLint yoffset,
                          GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid *pixels)
{
    struct Rgl *r;
    struct CoreTexLoad s;
    struct OwnRows o;
    ULONG k;

    if ((r = (struct Rgl *) context) == NULL)
    {
        RglHook_GLTexSubImage2D(context, target, level, xoffset, yoffset, width, height, format, type, pixels);
        return;
    }
    if (!r->core.unpack_plain && (k = RowsBegin(&r->core, &o, width, height, 0, format, type, pixels)) != 0)
    {
        if (k == 1)
        {
            Hook_GLTexSubImage2D(context, target, level, xoffset, yoffset, width, height, format, type, o.rows);
            RowsEnd(&r->core, &o);
        }
        return;
    }
    Core_TexLoadBegin(&r->core, &s);
    RglHook_GLTexSubImage2D(context, target, level, xoffset, yoffset, width, height, format, type, pixels);
    Core31_SubImaged(&r->core);
    if (r->core.tex_loss != 0)              /* (GLQuake's lightmaps: nothing more than this) */
        LoadEnd(r, &s, target, SubLevels(r, target, level, xoffset, yoffset, 0, width, height, 1, pixels), 0);
}

/* The same for the calls that load a whole image, and the question about it */
void Hook_GLTexImage2D(GLcontext context, GLenum target, GLint level, GLint internalformat, GLsizei width,
                       GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid *pixels)
{
    struct Rgl *r;
    struct CoreTexLoad s;
    struct OwnRows o;
    ULONG k;

    if ((r = (struct Rgl *) context) == NULL)
    {
        RglHook_GLTexImage2D(context, target, level, internalformat, width, height, border, format, type, pixels);
        return;
    }
    if (!r->core.unpack_plain && (k = RowsBegin(&r->core, &o, width, height, 0, format, type, pixels)) != 0)
    {
        if (k == 1)
        {
            Hook_GLTexImage2D(context, target, level, internalformat, width, height, border, format, type, o.rows);
            RowsEnd(&r->core, &o);
        }
        return;
    }
    Core_TexLoadBegin(&r->core, &s);
    RglHook_GLTexImage2D(context, target, level, internalformat, width, height, border, format, type, pixels);
    LoadEnd(r, &s, target, LEVEL(level), 0);
}

GLint Hook_GLUBuild2DMipmaps(GLcontext context, GLenum target, GLint internalFormat, GLsizei width,
                             GLsizei height, GLenum format, GLenum type, const GLvoid *data)
{
    struct Rgl *r;
    struct CoreTexLoad s;
    GLint e;

    if ((r = (struct Rgl *) context) == NULL)
        return RglHook_GLUBuild2DMipmaps(context, target, internalFormat, width, height, format, type, data);
    Core_TexLoadBegin(&r->core, &s);
    e = RglHook_GLUBuild2DMipmaps(context, target, internalFormat, width, height, format, type, data);
    LoadEnd(r, &s, target, (e == 0) ? 0xffffffffUL : 0UL, 1);
    return e;
}

/* Core_TexResident writes the program's array as longwords: MiniGL's
 * GLboolean is an unsigned int, not GL's byte (GLBench on Hamiller,
 * 2026-12-24: written as bytes, the answers never reached the program).
 * Another width does not compile. */
typedef char GLbooleanIsALongword[(sizeof(GLboolean) == sizeof(ULONG)) ? 1 : -1];

/* Every texture is resident (rglcompat.c), but for those whose texels went
 * with the texture heap: GL_FALSE until the program has loaded them again */
GLboolean Hook_GLAreTexturesResident(GLcontext context, GLsizei n, const GLuint *textures,
                                     GLboolean *residences)
{
    GLboolean all;

    all = RglHook_GLAreTexturesResident(context, n, textures, residences);
    if (all == GL_FALSE)
        return all;                     /* an error, or no context */
    /* GLuint is an unsigned int: 32 bits, as ULONG */
    return Core_TexResident(&((struct Rgl *) context)->core, n, (const ULONG *) textures,
                            (ULONG *) residences) ? GL_TRUE : GL_FALSE;
}

/* --- M8: reading a bound framebuffer object (2026-12-12) --------------------------
 * EXT_framebuffer_object 4.3: glReadPixels, glCopyTexImage2D and
 * glCopyTexSubImage2D read the framebuffer object bound, not the window.
 * rglread.c's and rglss.c's hooks read the window's bitmap and keep their
 * bytes (linked in front of cardflip.o: renamed alone), so with one bound
 * these read its texture level through core31.c's Core31_FboRead and pack
 * it here -- rglread.c's ToClient, PutComp and CopyRect again. GLBench's
 * tex.fbo.pingpong on Hamiller, 2026-12-12: glReadPixels from the FBO gave
 * the window's corner (101421FF) for all 4096 texels. */

struct FboTo
{
    UBYTE *pixels;              /* the request's first pixel, GL_PACK_SKIP_* applied */
    LONG x, y, x0;              /* the request's corner; the first column read */
    ULONG stride;               /* bytes a row (GL 1.1 4.3.2: the pack state) */
    ULONG cpp;                  /* bytes a pixel out */
    ULONG format;
    ULONG type, tsize;          /* the component type and its bytes */
    ULONG swap;                 /* GL_PACK_SWAP_BYTES */
    ULONG n;                    /* columns read */
};

/* One component (0..255) as type, GL 1.1 table 2.7's conversion */
static void FboPutComp(UBYTE *p, ULONG v, ULONG type, ULONG swap)
{
    ULONG u;
    float f;
    UBYTE *fb;

    switch (type)
    {
        case GL_UNSIGNED_BYTE:  p[0] = (UBYTE) v; return;
        case GL_BYTE:           p[0] = (UBYTE) (v >> 1); return;
        case GL_UNSIGNED_SHORT: u = v * 257UL; break;
        case GL_SHORT:          u = (v * 257UL) >> 1; break;
        case GL_UNSIGNED_INT:   u = v * 0x01010101UL; break;
        case GL_INT:            u = (v * 0x01010101UL) >> 1; break;
        default:                /* GL_FLOAT: its bytes, as the 68k keeps them */
            f = (float) v / 255.0f;
            fb = (UBYTE *) &f;
            u = ((ULONG) fb[0] << 24) | ((ULONG) fb[1] << 16) | ((ULONG) fb[2] << 8) | fb[3];
            break;
    }
    if (type == GL_UNSIGNED_SHORT || type == GL_SHORT)
    {
        p[swap ? 1 : 0] = (UBYTE) (u >> 8);
        p[swap ? 0 : 1] = (UBYTE) u;
        return;
    }
    p[swap ? 3 : 0] = (UBYTE) (u >> 24);
    p[swap ? 2 : 1] = (UBYTE) (u >> 16);
    p[swap ? 1 : 2] = (UBYTE) (u >> 8);
    p[swap ? 0 : 3] = (UBYTE) u;
}

static void FboToClient(APTR ud, LONG row, const ULONG *argb)
{
    struct FboTo *t;
    UBYTE *p;
    ULONG i, v, k, n, s;
    ULONG c[4];

    t = (struct FboTo *) ud;
    s = t->tsize;
    p = t->pixels + (ULONG) (row - t->y) * t->stride + (ULONG) (t->x0 - t->x) * t->cpp;
    for (i = 0; i < t->n; i++)
    {
        v = argb[i];
        n = 1;
        switch (t->format)
        {
            case GL_RGBA:
                c[0] = (v >> 16) & 0xff; c[1] = (v >> 8) & 0xff; c[2] = v & 0xff; c[3] = v >> 24;
                n = 4;
                break;
            case GL_RGB:
                c[0] = (v >> 16) & 0xff; c[1] = (v >> 8) & 0xff; c[2] = v & 0xff;
                n = 3;
                break;
            case GL_RED:    c[0] = (v >> 16) & 0xff; break;
            case GL_GREEN:  c[0] = (v >> 8) & 0xff; break;
            case GL_BLUE:   c[0] = v & 0xff; break;
            case GL_ALPHA:  c[0] = v >> 24; break;
            default:        /* GL_LUMINANCE(_ALPHA): GL's R + G + B, clamped */
                c[0] = ((v >> 16) & 0xff) + ((v >> 8) & 0xff) + (v & 0xff);
                if (c[0] > 255)
                    c[0] = 255;
                if (t->format == GL_LUMINANCE_ALPHA)
                {
                    c[1] = v >> 24;
                    n = 2;
                }
                break;
        }
        if (t->type == GL_UNSIGNED_BYTE)
            for (k = 0; k < n; k++)
                p[k] = (UBYTE) c[k];
        else
            for (k = 0; k < n; k++)
                FboPutComp(p + k * s, c[k], t->type, t->swap);
        p += t->cpp;
    }
}

static ULONG FboComps(ULONG format)
{
    switch (format)
    {
        case GL_RGBA:               return 4;
        case GL_RGB:                return 3;
        case GL_LUMINANCE_ALPHA:    return 2;
        case GL_RED:
        case GL_GREEN:
        case GL_BLUE:
        case GL_ALPHA:
        case GL_LUMINANCE:          return 1;
    }
    return 0;
}

static ULONG FboTypeSize(ULONG type)
{
    switch (type)
    {
        case GL_UNSIGNED_BYTE:
        case GL_BYTE:           return 1;
        case GL_UNSIGNED_SHORT:
        case GL_SHORT:          return 2;
        case GL_UNSIGNED_INT:
        case GL_INT:
        case GL_FLOAT:          return 4;
    }
    return 0;
}

/* glReadPixels from the bound FBO: rglread.c's checks, pack state and
 * clamp (the target is the FBO's level while it is bound) */
static void FboReadPixels(struct Rgl *r, LONG x, LONG y, LONG width, LONG height,
                          ULONG format, ULONG type, GLvoid *pixels)
{
    struct Core *c;
    struct FboTo t;
    ULONG *buf;
    LONG x0, x1, y0, y1;
    ULONG n, s, l, k, a;

    c = &r->core;
    if (width < 0 || height < 0)
    {
        Core_Error(c, GL_INVALID_VALUE);
        return;
    }
    if (format == GL_DEPTH_COMPONENT || format == GL_COLOR_INDEX)
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    n = FboComps(format);
    s = FboTypeSize(type);
    if (n == 0 || s == 0)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if (pixels == NULL || width == 0 || height == 0)
        return;
    l = c->pack_row ? c->pack_row : (ULONG) width;
    a = c->pack_align;
    if (s >= a)
        k = n * l;
    else
        k = (a / s) * ((s * n * l + a - 1) / a);
    t.stride = s * k;
    t.pixels = (UBYTE *) pixels + c->pack_skip_rows * t.stride + c->pack_skip_px * s * n;
    t.x = x;
    t.y = y;
    t.format = format;
    t.type = type;
    t.tsize = s;
    t.swap = c->pack_swap;
    t.cpp = n * s;
    x0 = (x < 0) ? 0 : x;
    y0 = (y < 0) ? 0 : y;
    x1 = x + width;
    y1 = y + height;
    if (x1 > (LONG) c->target.width)
        x1 = (LONG) c->target.width;
    if (y1 > (LONG) c->target.height)
        y1 = (LONG) c->target.height;
    if (x1 <= x0 || y1 <= y0)
        return;
    t.x0 = x0;
    t.n = (ULONG) (x1 - x0);
    buf = (ULONG *) AllocVec(t.n * 4, MEMF_ANY);
    if (buf == NULL || !Core31_FboRead(c, x0, x1, y0, y1, buf, FboToClient, &t))
        Core_Error(c, GL_OUT_OF_MEMORY);
    if (buf != NULL)
        FreeVec(buf);
}

void Hook_GLReadPixels(GLcontext context, GLint x, GLint y, GLsizei width, GLsizei height,
                       GLenum format, GLenum type, GLvoid *pixels)
{
    struct Rgl *r;

    r = (struct Rgl *) context;
    if (r == NULL || Core31_FboBound(&r->core) == 0 || IN_BEGIN(&r->core))
        SsHook_GLReadPixels(context, x, y, width, height, format, type, pixels);
    else
        FboReadPixels(r, x, y, width, height, format, type, pixels);
}

struct FboCopy
{
    UBYTE *buf;                 /* w x h RGBA */
    LONG x, y, x0;              /* the rectangle's corner; the first column read */
    ULONG w;                    /* the rectangle's width */
    ULONG n;                    /* columns read */
};

static void FboToCopy(APTR ud, LONG row, const ULONG *argb)
{
    struct FboCopy *t;
    UBYTE *p;
    ULONG i, v;

    t = (struct FboCopy *) ud;
    p = t->buf + ((ULONG) (row - t->y) * t->w + (ULONG) (t->x0 - t->x)) * 4;
    for (i = 0; i < t->n; i++)
    {
        v = argb[i];
        p[0] = (UBYTE) (v >> 16);
        p[1] = (UBYTE) (v >> 8);
        p[2] = (UBYTE) v;
        p[3] = (UBYTE) (v >> 24);
        p += 4;
    }
}

/* rglread.c's CopyArgs: GL's checks before the read. TRUE: go on. */
static BOOL FboCopyArgs(struct Rgl *r, ULONG target, LONG w, LONG h)
{
    if (IN_BEGIN(&r->core))
        Core_Error(&r->core, GL_INVALID_OPERATION);
    else if (target != GL_TEXTURE_2D)
        Core_Error(&r->core, GL_INVALID_ENUM);
    else if (w < 1 || h < 1 || w > CORE_MAX_TEXSIZE || h > CORE_MAX_TEXSIZE)
        Core_Error(&r->core, GL_INVALID_VALUE);
    else
        return TRUE;
    return FALSE;
}

/* The w x h rectangle at (x, y) of the bound FBO as RGBA bytes (AllocVec,
 * w * h * 4; outside the level black); NULL with a GL error raised */
static UBYTE *FboRect(struct Rgl *r, LONG x, LONG y, LONG w, LONG h)
{
    struct FboCopy t;
    UBYTE *buf;
    ULONG *row;
    LONG x0, x1, y0, y1;

    buf = (UBYTE *) AllocVec((ULONG) w * (ULONG) h * 4, MEMF_ANY | MEMF_CLEAR);
    if (buf == NULL)
    {
        Core_Error(&r->core, GL_OUT_OF_MEMORY);
        return NULL;
    }
    t.buf = buf;
    t.x = x;
    t.y = y;
    t.w = (ULONG) w;
    x0 = (x < 0) ? 0 : x;
    y0 = (y < 0) ? 0 : y;
    x1 = x + w;
    y1 = y + h;
    if (x1 > (LONG) r->core.target.width)
        x1 = (LONG) r->core.target.width;
    if (y1 > (LONG) r->core.target.height)
        y1 = (LONG) r->core.target.height;
    if (x1 > x0 && y1 > y0)
    {
        t.x0 = x0;
        t.n = (ULONG) (x1 - x0);
        row = (ULONG *) AllocVec(t.n * 4, MEMF_ANY);
        if (row == NULL || !Core31_FboRead(&r->core, x0, x1, y0, y1, row, FboToCopy, &t))
        {
            if (row != NULL)
                FreeVec(row);
            FreeVec(buf);
            Core_Error(&r->core, GL_OUT_OF_MEMORY);
            return NULL;
        }
        FreeVec(row);
    }
    return buf;
}

/* 1: the copies into textures read what they need here -- a framebuffer
 * object, or a supersampled window (rglss.c) in the program's pixels: up to
 * 0.76 they took the back buffer's, the lower left quarter of the area
 * enlarged with 2 x 2; 0: rglread.c's way */
static ULONG OwnRect(struct Rgl *r)
{
    ULONG rx, ry;

    if (Core31_FboBound(&r->core) != 0)
        return 1;
    Ss_Units((GLcontext) r, &rx, &ry);
    return (rx * ry > 1) ? 1UL : 0UL;
}

static UBYTE *TheRect(struct Rgl *r, LONG x, LONG y, LONG w, LONG h)
{
    return (Core31_FboBound(&r->core) != 0) ? FboRect(r, x, y, w, h) : Ss_CopyRect(r, x, y, w, h);
}

static void CopyTexImage(GLcontext context, GLenum target, GLint level, GLenum internalformat,
                         GLint x, GLint y, GLsizei width, GLsizei height, GLint border)
{
    struct Rgl *r;
    UBYTE *buf;

    r = (struct Rgl *) context;
    if (!OwnRect(r))
    {
        RglHook_GLCopyTexImage2D(context, target, level, internalformat, x, y, width, height, border);
        return;
    }
    if (!FboCopyArgs(r, target, width, height))
        return;
    if (border != 0)
    {
        Core_Error(&r->core, GL_INVALID_VALUE);
        return;
    }
    if ((buf = TheRect(r, x, y, width, height)) == NULL)
        return;
    Core_TexImage2D(&r->core, target, level, (LONG) internalformat, width, height, 0, GL_RGBA,
                    GL_UNSIGNED_BYTE, buf);
    FreeVec(buf);
}

void Hook_GLCopyTexImage2D(GLcontext context, GLenum target, GLint level, GLenum internalformat,
                           GLint x, GLint y, GLsizei width, GLsizei height, GLint border)
{
    struct Rgl *r;
    struct CoreTexLoad s;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core_TexLoadBegin(&r->core, &s);
    /* the rectangle read is the library's, its rows laid out: the program's
     * unpack state is not for it (up to 0.76 tex13.c, which stores
     * GL_RGB5_A1 and more, read it through that) */
    r->core.unpack_done = 1;
    CopyTexImage(context, target, level, internalformat, x, y, width, height, border);
    r->core.unpack_done = 0;
    LoadEnd(r, &s, target, LEVEL(level), 1);
}

void Hook_GLCopyTexSubImage2D(GLcontext context, GLenum target, GLint level, GLint xoffset,
                              GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height)
{
    struct Rgl *r;
    struct CoreTexLoad s;
    UBYTE *buf;

    r = (struct Rgl *) context;
    if (r == NULL)
        return;
    Core_TexLoadBegin(&r->core, &s);
    r->core.unpack_done = 1;                /* (as above) */
    if (!OwnRect(r))
        RglHook_GLCopyTexSubImage2D(context, target, level, xoffset, yoffset, x, y, width, height);
    else if (FboCopyArgs(r, target, width, height) && (buf = TheRect(r, x, y, width, height)) != NULL)
    {
        Core_TexSubImage2D(&r->core, target, level, xoffset, yoffset, width, height, GL_RGBA,
                           GL_UNSIGNED_BYTE, buf);
        FreeVec(buf);
    }
    r->core.unpack_done = 0;
    Core31_SubImaged(&r->core);
    LoadEnd(r, &s, target, SubLevels(r, target, level, xoffset, yoffset, 0, width, height, 1, r), 1);
}

/* --- M5: S3TC compressed textures (core31.c) ------------------------------------- */
void Hook_GLCompressedTexImage2D(GLcontext context, GLenum target, GLint level, GLenum internalformat,
                                 GLsizei width, GLsizei height, GLint border, GLsizei imageSize,
                                 const GLvoid *data)
{
    struct Rgl *r;
    struct CoreTexLoad s;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core_TexLoadBegin(&r->core, &s);
    Core31_CompressedTexImage2D(&r->core, target, level, internalformat, width, height, border,
                                imageSize, data);
    LoadEnd(r, &s, target, LEVEL(level), 0);
    NOTE31(r, "glCompressedTexImage2D", internalformat);
}

void Hook_GLCompressedTexSubImage2D(GLcontext context, GLenum target, GLint level, GLint xoffset,
                                    GLint yoffset, GLsizei width, GLsizei height, GLenum format,
                                    GLsizei imageSize, const GLvoid *data)
{
    struct Rgl *r;
    struct CoreTexLoad s;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core_TexLoadBegin(&r->core, &s);
    Core31_CompressedTexSubImage2D(&r->core, target, level, xoffset, yoffset, width, height, format,
                                   imageSize, data);
    LoadEnd(r, &s, target, SubLevels(r, target, level, xoffset, yoffset, 0, width, height, 1, data), 0);
    NOTE31(r, "glCompressedTexSubImage2D", format);
}

/* --- M4: stencil (252-255) -------------------------------------------------------
 * core31.c keeps the state; the first stencil call makes the context's
 * Z24S8 buffer (from the texture heap), and from then on the core's
 * validate sends its registers for every draw (0.71: no X31 group for it).
 * A context without a stencil call keeps the card's Z16 buffer and
 * GLQuake's code (the log says which). */

static void V31Stencil(struct Rgl *r, const char *name, ULONG arg)
{
    ULONG e;

    if (Core31_StencilWanted(&r->core))
    {
        e = Core31_Z24(&r->core);
        if (e != GL_NO_ERROR)
            Err(r, e, "the Z24S8 depth and stencil buffer (texture heap full)");
        else
            r->z24_kb = (Core31_Z24Bytes(&r->core) + 1023) / 1024;
    }
    NOTE31(r, name, arg);
}

void Hook_GLStencilFunc(GLcontext context, GLenum func, GLint ref, GLuint mask)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_StencilFunc(&r->core, func, ref, mask);
    V31Stencil(r, "glStencilFunc", func);
}

void Hook_GLStencilOp(GLcontext context, GLenum fail, GLenum zfail, GLenum zpass)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_StencilOp(&r->core, fail, zfail, zpass);
    V31Stencil(r, "glStencilOp", fail);
}

void Hook_GLStencilMask(GLcontext context, GLuint mask)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_StencilMask(&r->core, mask);
    V31Stencil(r, "glStencilMask", mask);
}

void Hook_GLClearStencil(GLcontext context, GLint s)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_ClearStencil(&r->core, s);
    V31Stencil(r, "glClearStencil", (ULONG) s);
}

/* --- M6: 3D textures (269-270): core31.c, its slices through tex13.c's uploads */

void Hook_GLTexImage3D(GLcontext context, GLenum target, GLint level, GLint internalformat, GLsizei width,
                       GLsizei height, GLsizei depth, GLint border, GLenum format, GLenum type,
                       const GLvoid *pixels)
{
    struct Rgl *r;
    struct CoreTexLoad s;
    struct OwnRows o;
    ULONG k;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    if (!r->core.unpack_plain && (k = RowsBegin(&r->core, &o, width, height, depth, format, type, pixels)) != 0)
    {
        if (k == 1)
        {
            Hook_GLTexImage3D(context, target, level, internalformat, width, height, depth, border, format,
                              type, o.rows);
            RowsEnd(&r->core, &o);
        }
        return;
    }
    Core_TexLoadBegin(&r->core, &s);
    Core31_TexImage3D(&r->core, target, level, internalformat, width, height, depth, border, format, type,
                      pixels);
    LoadEnd(r, &s, target, LEVEL(level), 0);
    NOTE31(r, "glTexImage3D", target);
}

void Hook_GLTexSubImage3D(GLcontext context, GLenum target, GLint level, GLint xoffset, GLint yoffset,
                          GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format,
                          GLenum type, const GLvoid *pixels)
{
    struct Rgl *r;
    struct CoreTexLoad s;
    struct OwnRows o;
    ULONG k;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    if (!r->core.unpack_plain && (k = RowsBegin(&r->core, &o, width, height, depth, format, type, pixels)) != 0)
    {
        if (k == 1)
        {
            Hook_GLTexSubImage3D(context, target, level, xoffset, yoffset, zoffset, width, height, depth, format,
                                 type, o.rows);
            RowsEnd(&r->core, &o);
        }
        return;
    }
    Core_TexLoadBegin(&r->core, &s);
    Core31_TexSubImage3D(&r->core, target, level, xoffset, yoffset, zoffset, width, height, depth, format,
                         type, pixels);
    LoadEnd(r, &s, target, SubLevels(r, target, level, xoffset, yoffset, zoffset, width, height, depth, pixels),
            1);
    NOTE31(r, "glTexSubImage3D", target);
}

/* --- M7: the raster position, glDrawPixels, glBitmap, glPixelZoom (263-266) ------
 * The R200 has no pixel path of its own: glDrawPixels is a texture of the
 * pixels drawn as a rectangle at the raster position (window-aligned, the
 * zoom its size), glBitmap an alpha texture of the bits drawn in the raster
 * colour with the alpha test, then the raster position moved. Both go
 * through the library's own calls with the state they need set for them
 * and put back afterwards; the program's fog, blending, depth, alpha and
 * scissor tests apply to their fragments, as GL says -- the fog from the
 * rectangle's own eye z, which is in -1..1 (PxZ), not from the raster
 * position's distance. A vertex program and a fragment shader are off for the
 * rectangle (VProg_Aside, 2026-12-27). A raster position is transformed here,
 * on the CPU (GL 1.1 2.12), and kept in the program's pixels: supersampling's
 * factors come in at the quad alone (PxRect). Depth and stencil pixels: GL_INVALID_OPERATION
 * (no such buffers to draw into here). */

static void MulV(const float *m, const float *in, float *out)
{
    ULONG i;

    for (i = 0; i < 4; i++)
        out[i] = m[i] * in[0] + m[4 + i] * in[1] + m[8 + i] * in[2] + m[12 + i] * in[3];
}

void Hook_GLRasterPos4f(GLcontext context, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    struct V31Ctx *v;
    struct Core *c;
    float obj[4], eye[4], clip[4];
    ULONG col, rx, ry;

    if ((v = Ctx31(context)) == NULL)
        return;
    c = &v->r->core;
    if (IN_BEGIN(c))
    {
        Err(v->r, GL_INVALID_OPERATION, "glRasterPos");
        return;
    }
    obj[0] = x; obj[1] = y; obj[2] = z; obj[3] = w;
    MulV(c->mv[c->mv_top].m, obj, eye);
    MulV(c->proj[c->proj_top].m, eye, clip);
    /* outside the view volume: the raster position is not valid */
    if (clip[3] <= 0.0f || clip[0] < -clip[3] || clip[0] > clip[3] || clip[1] < -clip[3]
        || clip[1] > clip[3] || clip[2] < -clip[3] || clip[2] > clip[3])
    {
        v->rp_valid = 0;
        return;
    }
    v->rp[0] = (float) c->vp_x + (clip[0] / clip[3] + 1.0f) * (float) c->vp_w * 0.5f;
    v->rp[1] = (float) c->vp_y + (clip[1] / clip[3] + 1.0f) * (float) c->vp_h * 0.5f;
    Ss_Units(context, &rx, &ry);
    if (rx * ry > 1)                /* the viewport is the back buffer's (rglss.c) */
    {
        v->rp[0] /= (float) rx;
        v->rp[1] /= (float) ry;
    }
    v->rp[2] = c->depth_near + (clip[2] / clip[3] + 1.0f) * 0.5f * (c->depth_far - c->depth_near);
    v->rp[3] = clip[3];
    col = c->cur_color;             /* a << 24 | b << 16 | g << 8 | r */
    v->rp_color[0] = (float) (col & 0xffUL) / 255.0f;
    v->rp_color[1] = (float) ((col >> 8) & 0xffUL) / 255.0f;
    v->rp_color[2] = (float) ((col >> 16) & 0xffUL) / 255.0f;
    v->rp_color[3] = (float) ((col >> 24) & 0xffUL) / 255.0f;
    v->rp_valid = 1;
}

void Hook_GLPixelZoom(GLcontext context, GLfloat xfactor, GLfloat yfactor)
{
    struct V31Ctx *v;

    if ((v = Ctx31(context)) == NULL)
        return;
    v->zoom_x = xfactor;
    v->zoom_y = yfactor;
}

/* the state a pixel rectangle is drawn with, and back */
struct PxState
{
    ULONG au, en[CORE_UNITS], bound0, env0, gen_s, gen_t, cull, mode, color, colorf_set;
    float st[2], r0, colorf[4];
    ULONG progs;                /* VProg_Aside's */
};

static ULONG UnitOn(struct Core *c, ULONG u)
{
    return c->x_route ? ((c->en_2d >> u) & 1UL) : c->tex_enabled[u];
}

static void PxBegin(struct V31Ctx *v, ULONG tex, ULONG env, struct PxState *s)
{
    struct Core *c;
    GLcontext ctx;
    ULONG u;

    c = &v->r->core;
    ctx = (GLcontext) v->r;
    s->progs = VProg_Aside(c);
    s->au = c->active_unit;
    s->mode = Core31_VbMatrixModeOf(c);     /* (GL_MODELVIEW1_ARB on: selected again, 2026-12-27) */
    /* the current colour and unit 0's coordinate, kept as polymode.c keeps them */
    s->color = c->cur_color;
    s->colorf_set = c->colorf_set;
    CopyMem(c->cur_colorf, s->colorf, sizeof(s->colorf));
    s->st[0] = c->cur_st[0][0];
    s->st[1] = c->cur_st[0][1];
    s->r0 = c->cur_r[0];
    for (u = CORE_UNITS; u-- > 0; )
    {
        s->en[u] = UnitOn(c, u);
        if (u != 0 && s->en[u])
        {
            MiniGLDispatchTable.GLActiveTextureARB(ctx, GL_TEXTURE0_ARB + u);
            MiniGLDispatchTable.MGLSetState(ctx, GL_TEXTURE_2D, GL_FALSE);
        }
    }
    MiniGLDispatchTable.GLActiveTextureARB(ctx, GL_TEXTURE0_ARB);
    s->bound0 = c->x_route ? c->bound_2d[0] : c->bound[0];
    s->env0 = c->tex_env[0];
    s->gen_s = Core_TexGenEnabled(c, GL_TEXTURE_GEN_S);
    s->gen_t = Core_TexGenEnabled(c, GL_TEXTURE_GEN_T);
    s->cull = (c->enables & EN_CULL_FACE) ? 1UL : 0UL;
    if (s->gen_s)
        MiniGLDispatchTable.MGLSetState(ctx, GL_TEXTURE_GEN_S, GL_FALSE);
    if (s->gen_t)
        MiniGLDispatchTable.MGLSetState(ctx, GL_TEXTURE_GEN_T, GL_FALSE);
    if (s->cull)
        MiniGLDispatchTable.MGLSetState(ctx, GL_CULL_FACE, GL_FALSE);
    MiniGLDispatchTable.GLBindTexture(ctx, GL_TEXTURE_2D, tex);
    /* the scratch texture was filled since its last draw: TXOFFSET again,
     * which drops the R200's texel cache (the register's shadow would keep
     * it from going out: GLV31's second glDrawPixels showed the first's
     * pixels, Hamiller 2026-12-12) */
    DIRTY_UNIT(c, 0);
    c->hw_tex[0][6] = 0xffffffffUL;
    if (!s->en[0])
        MiniGLDispatchTable.MGLSetState(ctx, GL_TEXTURE_2D, GL_TRUE);
    MiniGLDispatchTable.GLTexEnvi(ctx, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (GLint) env);
    /* window coordinates: x and y as they are, z from the depth range back
     * to -1..1 (glOrtho -1, 1 maps eye z -1 to window near) */
    MiniGLDispatchTable.GLMatrixMode(ctx, GL_TEXTURE);
    MiniGLDispatchTable.GLPushMatrix(ctx);
    MiniGLDispatchTable.GLLoadIdentity(ctx);
    MiniGLDispatchTable.GLMatrixMode(ctx, GL_PROJECTION);
    MiniGLDispatchTable.GLPushMatrix(ctx);
    MiniGLDispatchTable.GLLoadIdentity(ctx);
    MiniGLDispatchTable.GLOrtho(ctx, (GLdouble) c->vp_x, (GLdouble) (c->vp_x + c->vp_w), (GLdouble) c->vp_y,
                                (GLdouble) (c->vp_y + c->vp_h), -1.0, 1.0);
    MiniGLDispatchTable.GLMatrixMode(ctx, GL_MODELVIEW);
    MiniGLDispatchTable.GLPushMatrix(ctx);
    MiniGLDispatchTable.GLLoadIdentity(ctx);
}

static void PxEnd(struct V31Ctx *v, const struct PxState *s)
{
    struct Core *c;
    GLcontext ctx;
    ULONG u;

    c = &v->r->core;
    ctx = (GLcontext) v->r;
    MiniGLDispatchTable.GLMatrixMode(ctx, GL_MODELVIEW);
    MiniGLDispatchTable.GLPopMatrix(ctx);
    MiniGLDispatchTable.GLMatrixMode(ctx, GL_PROJECTION);
    MiniGLDispatchTable.GLPopMatrix(ctx);
    MiniGLDispatchTable.GLMatrixMode(ctx, GL_TEXTURE);
    MiniGLDispatchTable.GLPopMatrix(ctx);
    MiniGLDispatchTable.GLMatrixMode(ctx, s->mode);
    MiniGLDispatchTable.GLTexEnvi(ctx, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (GLint) s->env0);
    if (!s->en[0])
        MiniGLDispatchTable.MGLSetState(ctx, GL_TEXTURE_2D, GL_FALSE);
    MiniGLDispatchTable.GLBindTexture(ctx, GL_TEXTURE_2D, s->bound0);
    if (s->gen_s)
        MiniGLDispatchTable.MGLSetState(ctx, GL_TEXTURE_GEN_S, GL_TRUE);
    if (s->gen_t)
        MiniGLDispatchTable.MGLSetState(ctx, GL_TEXTURE_GEN_T, GL_TRUE);
    if (s->cull)
        MiniGLDispatchTable.MGLSetState(ctx, GL_CULL_FACE, GL_TRUE);
    for (u = 1; u < CORE_UNITS; u++)
        if (s->en[u])
        {
            MiniGLDispatchTable.GLActiveTextureARB(ctx, GL_TEXTURE0_ARB + u);
            MiniGLDispatchTable.MGLSetState(ctx, GL_TEXTURE_2D, GL_TRUE);
        }
    MiniGLDispatchTable.GLActiveTextureARB(ctx, GL_TEXTURE0_ARB + s->au);
    c->cur_color = s->color;
    c->colorf_set = s->colorf_set;
    CopyMem((APTR) s->colorf, c->cur_colorf, sizeof(s->colorf));
    c->cur_st[0][0] = s->st[0];
    c->cur_st[0][1] = s->st[1];
    c->cur_r[0] = s->r0;
    VProg_AsideEnd(c, s->progs);
}

/* the rectangle [x0, x1] x [y0, y1] at depth z (window), texture 0..s, 0..t */
static void PxQuad(GLcontext ctx, float x0, float y0, float x1, float y1, float z, float s, float t)
{
    V31_Prep((struct Rgl *) ctx, GL_QUADS);     /* the library's own glBegin: core31.c's registers here */
    MiniGLDispatchTable.GLBegin(ctx, GL_QUADS);
    MiniGLDispatchTable.GLTexCoord2f(ctx, 0.0f, 0.0f);
    MiniGLDispatchTable.GLVertex4f(ctx, x0, y0, z, 1.0f);
    MiniGLDispatchTable.GLTexCoord2f(ctx, s, 0.0f);
    MiniGLDispatchTable.GLVertex4f(ctx, x1, y0, z, 1.0f);
    MiniGLDispatchTable.GLTexCoord2f(ctx, s, t);
    MiniGLDispatchTable.GLVertex4f(ctx, x1, y1, z, 1.0f);
    MiniGLDispatchTable.GLTexCoord2f(ctx, 0.0f, t);
    MiniGLDispatchTable.GLVertex4f(ctx, x0, y1, z, 1.0f);
    MiniGLDispatchTable.GLEnd(ctx);
    V31_Post((struct Rgl *) ctx);
}

/* PxQuad for a rectangle in the program's window pixels. With supersampling
 * its corners go to the pixels' edges first, the ones it covers without: a
 * pixel is the picture's, not half of two. */
static void PxRect(GLcontext ctx, float x0, float y0, float x1, float y1, float z, float s, float t)
{
    ULONG rx, ry;

    Ss_Units(ctx, &rx, &ry);
    if (rx * ry > 1)
    {
        x0 = (float) (-(LONG) rx * Core_Floor(0.5f - x0));
        x1 = (float) (-(LONG) rx * Core_Floor(0.5f - x1));
        y0 = (float) ((LONG) ry * Core_Floor(y0 + 0.5f));
        y1 = (float) ((LONG) ry * Core_Floor(y1 + 0.5f));
    }
    PxQuad(ctx, x0, y0, x1, y1, z, s, t);
}

/* the raster position's window z as the eye z of glOrtho(.., -1, 1): back
 * through the depth range to -1..1, then GL's sign (eye -1 is window near) */
static float PxZ(struct Core *c, float wz)
{
    float d;

    d = c->depth_far - c->depth_near;
    if (d == 0.0f)
        return 1.0f;
    return -(2.0f * (wz - c->depth_near) / d - 1.0f);
}

static ULONG Pot(ULONG v)
{
    ULONG p;

    p = 1;
    while (p < v)
        p <<= 1;
    return p;
}

/* the scratch texture name, its size grown to w x h (powers of two),
 * nearest filtering, clamped; FALSE when it cannot be */
static BOOL PxTex(struct V31Ctx *v, ULONG *name, ULONG *tw, ULONG *th, ULONG w, ULONG h, GLint internal,
                  GLenum format)
{
    GLcontext ctx;
    struct Core *c;
    ULONG bound, nw, nh;

    ctx = (GLcontext) v->r;
    c = &v->r->core;
    nw = Pot(w);
    nh = Pot(h);
    if (nw > CORE_MAX_TEXSIZE || nh > CORE_MAX_TEXSIZE)
        return FALSE;
    bound = c->x_route ? c->bound_2d[c->active_unit] : c->bound[c->active_unit];
    if (*name == 0)
    {
        *name = V31_PX_NAME;
        *tw = *th = 0;
    }
    /* deleted or respecified by the program since (a name of its own): anew */
    if (c->tex[*name] == NULL || c->tex[*name]->gpu == 0 || c->tex[*name]->w != *tw || c->tex[*name]->h != *th)
        *tw = *th = 0;
    if (nw > *tw || nh > *th)
    {
        if (*tw > nw)
            nw = *tw;
        if (*th > nh)
            nh = *th;
        MiniGLDispatchTable.GLBindTexture(ctx, GL_TEXTURE_2D, *name);
        MiniGLDispatchTable.GLTexParameteri(ctx, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        MiniGLDispatchTable.GLTexParameteri(ctx, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        MiniGLDispatchTable.GLTexParameteri(ctx, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
        MiniGLDispatchTable.GLTexParameteri(ctx, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
        MiniGLDispatchTable.GLTexImage2D(ctx, GL_TEXTURE_2D, 0, internal, (GLsizei) nw, (GLsizei) nh, 0,
                                         format, GL_UNSIGNED_BYTE, NULL);
        MiniGLDispatchTable.GLBindTexture(ctx, GL_TEXTURE_2D, bound);
        if (c->error != GL_NO_ERROR && c->error == GL_OUT_OF_MEMORY)
            return FALSE;
        *tw = nw;
        *th = nh;
    }
    return TRUE;
}

void Hook_GLDrawPixels(GLcontext context, GLsizei width, GLsizei height, GLenum format, GLenum type,
                       const GLvoid *pixels)
{
    struct V31Ctx *v;
    struct Core *c;
    GLcontext ctx;
    struct PxState s;
    ULONG bound;

    if ((v = Ctx31(context)) == NULL)
        return;
    c = &v->r->core;
    ctx = context;
    if (IN_BEGIN(c))
    {
        Err(v->r, GL_INVALID_OPERATION, "glDrawPixels");
        return;
    }
    if (width < 0 || height < 0)
    {
        Err(v->r, GL_INVALID_VALUE, "glDrawPixels");
        return;
    }
    if (format == GL_DEPTH_COMPONENT || format == GL_STENCIL_INDEX)
    {
        Err(v->r, GL_INVALID_OPERATION, "glDrawPixels (depth, stencil)");
        return;
    }
    if (!v->rp_valid || width == 0 || height == 0 || pixels == NULL)
        return;
    if (!PxTex(v, &v->px_tex, &v->px_w, &v->px_h, (ULONG) width, (ULONG) height, GL_RGBA8, GL_RGBA))
    {
        Err(v->r, GL_OUT_OF_MEMORY, "glDrawPixels");
        return;
    }
    /* the pixels into it, through the program's unpack state */
    bound = c->x_route ? c->bound_2d[c->active_unit] : c->bound[c->active_unit];
    MiniGLDispatchTable.GLBindTexture(ctx, GL_TEXTURE_2D, v->px_tex);
    MiniGLDispatchTable.GLTexSubImage2D(ctx, GL_TEXTURE_2D, 0, 0, 0, width, height, format, type, pixels);
    MiniGLDispatchTable.GLBindTexture(ctx, GL_TEXTURE_2D, bound);
    PxBegin(v, v->px_tex, GL_REPLACE, &s);
    PxRect(ctx, v->rp[0], v->rp[1], v->rp[0] + (float) width * v->zoom_x, v->rp[1] + (float) height * v->zoom_y,
           PxZ(c, v->rp[2]), (float) width / (float) v->px_w, (float) height / (float) v->px_h);
    PxEnd(v, &s);
}

void Hook_GLBitmap(GLcontext context, GLsizei width, GLsizei height, GLfloat xorig, GLfloat yorig,
                   GLfloat xmove, GLfloat ymove, const GLubyte *bitmap)
{
    struct V31Ctx *v;
    struct Core *c;
    GLcontext ctx;
    struct PxState s;
    struct CoreStore u;
    struct V31Glyph *g;
    struct CoreTex *t;
    UBYTE *a;
    const UBYTE *row;
    ULONG x, y, stride, bit, how, bound, alpha_on, func, sum, k, gi, name, tw, th;
    float ref;

    if ((v = Ctx31(context)) == NULL)
        return;
    c = &v->r->core;
    ctx = context;
    if (IN_BEGIN(c))
    {
        Err(v->r, GL_INVALID_OPERATION, "glBitmap");
        return;
    }
    if (width < 0 || height < 0)
    {
        Err(v->r, GL_INVALID_VALUE, "glBitmap");
        return;
    }
    if (!v->rp_valid)
        return;                         /* an invalid raster position: nothing, not even the move */
    if (width > 0 && height > 0 && bitmap != NULL)
    {
        /* the bits as the unpack state lays them out (GL_UNPACK_ALIGNMENT,
         * the row length, the skips; MSB first unless GL_UNPACK_LSB_FIRST) */
        row = Core31_BitRows((const UBYTE *) bitmap, (ULONG) width, c->unpack_align, c->unpack_row,
                             c->unpack_skip_px, c->unpack_skip_rows, &stride, &bit);
        how = c->unpack_lsb + 2 * bit;
        sum = 0;
        for (k = 0; k < (ULONG) (height - 1) * stride + (bit + (ULONG) width + 7) / 8; k++)
            sum = sum * 31 + row[k];
        /* a glyph drawn before (GLUT's fonts: the same bitmaps again and
         * again) keeps its texture: no upload, so no wait for the card to
         * finish the last glyph drawn from it (Core_TexHazard) -- the one
         * scratch texture refilled every call waited every time (GLBench
         * traffic.bitmap: 0.74 Kcall/s) */
        g = NULL;
        gi = V31_GLYPHS;
        for (k = 0; k < V31_GLYPHS; k++)
            if (v->glyph[k].tw != 0 && v->glyph[k].bits == row && v->glyph[k].w == (ULONG) width
                && v->glyph[k].h == (ULONG) height && v->glyph[k].stride == stride
                && v->glyph[k].how == how && v->glyph[k].sum == sum)
            {
                gi = k;
                t = c->tex[V31_GLYPH_NAME0 - k];
                if (t != NULL && t->gpu != 0 && t->w == v->glyph[k].tw && t->h == v->glyph[k].th)
                    g = &v->glyph[k];
                break;
            }
        if (g == NULL)
        {
            if (gi == V31_GLYPHS)
            {
                gi = v->glyph_next;
                v->glyph_next = (v->glyph_next + 1) % V31_GLYPHS;
            }
            g = &v->glyph[gi];
            g->tw = 0;
            tw = Pot((ULONG) width);
            th = Pot((ULONG) height);
            if (tw > CORE_MAX_TEXSIZE || th > CORE_MAX_TEXSIZE
                || (a = (UBYTE *) AllocVec(tw * th, MEMF_ANY | MEMF_CLEAR)) == NULL)
                g = NULL;
            else
            {
                for (y = 0; y < (ULONG) height; y++)
                    for (x = 0; x < (ULONG) width; x++)
                        a[y * tw + x] = CORE31_BIT(row + y * stride, bit + x, c->unpack_lsb) ? 255 : 0;
                bound = c->x_route ? c->bound_2d[c->active_unit] : c->bound[c->active_unit];
                MiniGLDispatchTable.GLBindTexture(ctx, GL_TEXTURE_2D, V31_GLYPH_NAME0 - gi);
                Core31_StorePlain(c, &u);
                MiniGLDispatchTable.GLTexImage2D(ctx, GL_TEXTURE_2D, 0, GL_ALPHA, (GLsizei) tw, (GLsizei) th, 0,
                                                 GL_ALPHA, GL_UNSIGNED_BYTE, a);
                Core31_StoreBack(c, &u);
                MiniGLDispatchTable.GLTexParameteri(ctx, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                MiniGLDispatchTable.GLTexParameteri(ctx, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                MiniGLDispatchTable.GLTexParameteri(ctx, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
                MiniGLDispatchTable.GLTexParameteri(ctx, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
                MiniGLDispatchTable.GLBindTexture(ctx, GL_TEXTURE_2D, bound);
                FreeVec(a);
                t = c->tex[V31_GLYPH_NAME0 - gi];
                if (t != NULL && t->gpu != 0)
                {
                    g->bits = row;
                    g->w = (ULONG) width;
                    g->h = (ULONG) height;
                    g->stride = stride;
                    g->how = how;
                    g->sum = sum;
                    g->tw = tw;
                    g->th = th;
                }
                else
                    g = NULL;
            }
        }
    }
    else
        g = NULL;
    if (g != NULL)
    {
        name = V31_GLYPH_NAME0 - gi;
        /* the raster colour where a bit is set (the alpha test keeps the rest out) */
        alpha_on = (c->enables & EN_ALPHA_TEST) ? 1UL : 0UL;
        func = c->alpha_func;
        ref = c->alpha_ref;
        PxBegin(v, name, GL_MODULATE, &s);
        MiniGLDispatchTable.GLColor4f(ctx, v->rp_color[0], v->rp_color[1], v->rp_color[2], v->rp_color[3]);
        MiniGLDispatchTable.GLAlphaFunc(ctx, GL_GREATER, 0.0f);
        if (!alpha_on)
            MiniGLDispatchTable.MGLSetState(ctx, GL_ALPHA_TEST, GL_TRUE);
        PxRect(ctx, (float) Core_Floor(v->rp[0] - xorig + 0.5f), (float) Core_Floor(v->rp[1] - yorig + 0.5f),
               (float) Core_Floor(v->rp[0] - xorig + 0.5f) + (float) width,
               (float) Core_Floor(v->rp[1] - yorig + 0.5f) + (float) height,
               PxZ(c, v->rp[2]), (float) width / (float) g->tw, (float) height / (float) g->th);
        if (!alpha_on)
            MiniGLDispatchTable.MGLSetState(ctx, GL_ALPHA_TEST, GL_FALSE);
        MiniGLDispatchTable.GLAlphaFunc(ctx, func, ref);
        PxEnd(v, &s);
    }
    v->rp[0] += xmove;
    v->rp[1] += ymove;
}

static ULONG V31PxQuery(struct Rgl *r, GLenum pname, float *v)
{
    struct V31Ctx *x;
    ULONG i;

    x = V31Of(r, FALSE);
    switch (pname)
    {
        case GL_CURRENT_RASTER_POSITION:
            for (i = 0; i < 4; i++)
                v[i] = x ? x->rp[i] : (i == 3 ? 1.0f : 0.0f);
            return 4;
        case GL_CURRENT_RASTER_POSITION_VALID:
            v[0] = x ? (float) x->rp_valid : 1.0f;
            return 1;
        case GL_CURRENT_RASTER_COLOR:
            for (i = 0; i < 4; i++)
                v[i] = x ? x->rp_color[i] : 1.0f;
            return 4;
        case GL_ZOOM_X:     v[0] = x ? x->zoom_x : 1.0f; return 1;
        case GL_ZOOM_Y:     v[0] = x ? x->zoom_y : 1.0f; return 1;
    }
    return 0;
}

#ifndef GL_DEPTH24_STENCIL8_EXT
#define GL_DEPTH24_STENCIL8_EXT 0x88F0      /* EXT_packed_depth_stencil */
#endif
#ifndef GL_DEPTH_COMPONENT24
#define GL_DEPTH_COMPONENT24 0x81A6
#endif
#ifndef GL_DEPTH_COMPONENT32
#define GL_DEPTH_COMPONENT32 0x81A7
#endif

/* --- M8: framebuffer objects (216-232) --------------------------------------------
 * GL_EXT_framebuffer_object's first cut: GL_COLOR_ATTACHMENT0 a 2D texture
 * level in a format the R200 draws (RGBA8, RGB565, RGB5_A1, RGBA4: core31.c
 * Core31_FboFormat), GL_DEPTH_ATTACHMENT a DEPTH_COMPONENT(16) renderbuffer
 * (Z16 in the heap: 64-pixel tiles across, bands of 16 rows). Everything
 * else -- colour renderbuffers, depth textures, Z24 and stencil
 * renderbuffers, 1D/3D/cube attachments -- says
 * GL_FRAMEBUFFER_UNSUPPORTED_EXT. A complete framebuffer bound: the core
 * draws into it (upright), an incomplete one: into the window still (GL
 * would refuse the draws). glGenerateMipmapEXT: not yet. Unbind before
 * mglSwitchDisplay: the present shows the target it finds. */

static struct V31Fb *FbOf(struct V31Ctx *v, ULONG name, BOOL make)
{
    ULONG i;

    if (name == 0)
        return NULL;
    for (i = 0; i < V31_FBOS; i++)
        if (v->fb[i].name == name)
            return &v->fb[i];
    if (!make)
        return NULL;
    for (i = 0; i < V31_FBOS; i++)
        if (v->fb[i].name == 0)
        {
            v->fb[i].name = name;
            v->fb[i].tex = v->fb[i].level = v->fb[i].tex_bad = 0;
            v->fb[i].depth_rb = v->fb[i].other = 0;
            return &v->fb[i];
        }
    return NULL;
}

static struct V31Rb *RbOf(struct V31Ctx *v, ULONG name, BOOL make)
{
    ULONG i;

    if (name == 0)
        return NULL;
    for (i = 0; i < V31_FBOS; i++)
        if (v->rb[i].name == name)
            return &v->rb[i];
    if (!make)
        return NULL;
    for (i = 0; i < V31_FBOS; i++)
        if (v->rb[i].name == 0)
        {
            v->rb[i].name = name;
            v->rb[i].fmt = v->rb[i].w = v->rb[i].h = v->rb[i].pitch = 0;
            v->rb[i].off = 0xffffffffUL;
            return &v->rb[i];
        }
    return NULL;
}

static ULONG IsZ16(ULONG fmt)
{
    return (fmt == GL_DEPTH_COMPONENT || fmt == GL_DEPTH_COMPONENT16) ? 1UL : 0UL;
}

static ULONG FbStatus(struct V31Ctx *v, struct V31Fb *f)
{
    struct V31Rb *rb;
    ULONG w, h;

    if (f->tex == 0 && f->depth_rb == 0 && f->other == 0 && !f->tex_bad)
        return GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT_EXT;
    if (f->tex_bad || f->other)
        return GL_FRAMEBUFFER_UNSUPPORTED_EXT;
    if (f->tex == 0)
        return GL_FRAMEBUFFER_INCOMPLETE_DRAW_BUFFER_EXT;   /* nothing for COLOR_ATTACHMENT0 */
    if (Core31_FboFormat(&v->r->core, f->tex, f->level, &w, &h) == 0)
        return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EXT;    /* no such level, or not drawable here */
    if (f->depth_rb != 0)
    {
        rb = RbOf(v, f->depth_rb, FALSE);
        if (rb == NULL || rb->fmt == 0)
            return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EXT;
        if (!IsZ16(rb->fmt) || rb->off == 0xffffffffUL)
            return GL_FRAMEBUFFER_UNSUPPORTED_EXT;
        if (rb->w != w || rb->h != h)
            return GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS_EXT;
    }
    return GL_FRAMEBUFFER_COMPLETE_EXT;
}

/* The bound framebuffer drawn into when complete, else the window */
static void FbApply(struct V31Ctx *v)
{
    struct Core *c;
    struct V31Fb *f;
    struct V31Rb *rb;
    ULONG e;

    c = &v->r->core;
    f = FbOf(v, v->fb_bound, FALSE);
    if (f == NULL || FbStatus(v, f) != GL_FRAMEBUFFER_COMPLETE_EXT)
    {
        Core31_FboOff(c);
        return;
    }
    rb = (f->depth_rb != 0) ? RbOf(v, f->depth_rb, FALSE) : NULL;
    e = Core31_FboOn(c, f->tex, f->level, rb ? rb->off : 0xffffffffUL, rb ? rb->pitch : 0);
    if (e != GL_NO_ERROR)
        Err(v->r, e, "glBindFramebufferEXT");
    else
        Arm31(v->r);                    /* every draw through Core31_Prep: drawn upright */
}

/* (a name used by the bound framebuffer changed: it again) */
static void FbChanged(struct V31Ctx *v, ULONG fb_name)
{
    if (fb_name != 0 && fb_name == v->fb_bound)
        FbApply(v);
}

static struct V31Ctx *FbCtx(GLcontext context, GLenum target, GLenum want, const char *name)
{
    struct V31Ctx *v;

    if ((v = Ctx31(context)) == NULL)
        return NULL;
    if (IN_BEGIN(&v->r->core))
    {
        Err(v->r, GL_INVALID_OPERATION, name);
        return NULL;
    }
    if (target != want)
    {
        Err(v->r, GL_INVALID_ENUM, name);
        return NULL;
    }
    return v;
}

void Hook_GLGenFramebuffers(GLcontext context, GLsizei n, GLuint *names)
{
    struct V31Ctx *v;
    GLsizei i;

    if ((v = Ctx31(context)) == NULL || names == NULL)
        return;
    if (n < 0)
    {
        Err(v->r, GL_INVALID_VALUE, "glGenFramebuffersEXT");
        return;
    }
    for (i = 0; i < n; i++)
    {
        do
            v->fb_next++;
        while (v->fb_next == 0 || FbOf(v, v->fb_next, FALSE) != NULL);
        names[i] = v->fb_next;
    }
}

void Hook_GLGenRenderbuffers(GLcontext context, GLsizei n, GLuint *names)
{
    struct V31Ctx *v;
    GLsizei i;

    if ((v = Ctx31(context)) == NULL || names == NULL)
        return;
    if (n < 0)
    {
        Err(v->r, GL_INVALID_VALUE, "glGenRenderbuffersEXT");
        return;
    }
    for (i = 0; i < n; i++)
    {
        do
            v->rb_next++;
        while (v->rb_next == 0 || RbOf(v, v->rb_next, FALSE) != NULL);
        names[i] = v->rb_next;
    }
}

GLboolean Hook_GLIsFramebuffer(GLcontext context, GLuint name)
{
    struct V31Ctx *v;

    v = Ctx31(context);
    return (v != NULL && FbOf(v, name, FALSE) != NULL) ? GL_TRUE : GL_FALSE;
}

GLboolean Hook_GLIsRenderbuffer(GLcontext context, GLuint name)
{
    struct V31Ctx *v;

    v = Ctx31(context);
    return (v != NULL && RbOf(v, name, FALSE) != NULL) ? GL_TRUE : GL_FALSE;
}

void Hook_GLBindFramebuffer(GLcontext context, GLenum target, GLuint name)
{
    struct V31Ctx *v;

    if ((v = FbCtx(context, target, GL_FRAMEBUFFER_EXT, "glBindFramebufferEXT")) == NULL)
        return;
    if (name != 0 && FbOf(v, name, TRUE) == NULL)
    {
        Err(v->r, GL_OUT_OF_MEMORY, "glBindFramebufferEXT (32 framebuffers)");
        return;
    }
    if (name == v->fb_bound)
        return;
    v->fb_bound = name;
    FbApply(v);
    NOTE31(v->r, "glBindFramebufferEXT", name);
}

void Hook_GLBindRenderbuffer(GLcontext context, GLenum target, GLuint name)
{
    struct V31Ctx *v;

    if ((v = FbCtx(context, target, GL_RENDERBUFFER_EXT, "glBindRenderbufferEXT")) == NULL)
        return;
    if (name != 0 && RbOf(v, name, TRUE) == NULL)
    {
        Err(v->r, GL_OUT_OF_MEMORY, "glBindRenderbufferEXT (32 renderbuffers)");
        return;
    }
    v->rb_bound = name;
}

static void RbStorageFree(struct V31Ctx *v, struct V31Rb *rb)
{
    if (rb->off != 0xffffffffUL)
        Heap_Free(&v->r->core, rb->off);
    rb->off = 0xffffffffUL;
}

/* The two deletes' context, NULL inside glBegin (as FbCtx, which wants a
 * target): unbinding would write into the open packet */
static struct V31Ctx *DelCtx(GLcontext context, const char *name)
{
    struct V31Ctx *v;

    if ((v = Ctx31(context)) != NULL && IN_BEGIN(&v->r->core))
    {
        Err(v->r, GL_INVALID_OPERATION, name);
        return NULL;
    }
    return v;
}

void Hook_GLDeleteFramebuffers(GLcontext context, GLsizei n, const GLuint *names)
{
    struct V31Ctx *v;
    struct V31Fb *f;
    GLsizei i;

    if ((v = DelCtx(context, "glDeleteFramebuffersEXT")) == NULL || names == NULL || n <= 0)
        return;
    for (i = 0; i < n; i++)
    {
        if ((f = FbOf(v, names[i], FALSE)) == NULL)
            continue;
        if (v->fb_bound == names[i])
        {
            v->fb_bound = 0;
            Core31_FboOff(&v->r->core);     /* GL: deleting the bound one binds 0 */
        }
        f->name = 0;
    }
}

void Hook_GLDeleteRenderbuffers(GLcontext context, GLsizei n, const GLuint *names)
{
    struct V31Ctx *v;
    struct V31Rb *rb;
    GLsizei i;
    ULONG k;

    if ((v = DelCtx(context, "glDeleteRenderbuffersEXT")) == NULL || names == NULL || n <= 0)
        return;
    for (i = 0; i < n; i++)
    {
        if ((rb = RbOf(v, names[i], FALSE)) == NULL)
            continue;
        if (v->rb_bound == names[i])
            v->rb_bound = 0;
        /* detached from the bound framebuffer (GL: only from the bound one) */
        for (k = 0; k < V31_FBOS; k++)
            if (v->fb[k].name != 0 && v->fb[k].name == v->fb_bound && v->fb[k].depth_rb == names[i])
            {
                v->fb[k].depth_rb = 0;
                FbApply(v);
            }
        if (Core31_FboBound(&v->r->core) != 0 && v->fb_bound != 0)
            FbApply(v);                 /* (before its memory goes) */
        RbStorageFree(v, rb);
        rb->name = 0;
    }
}

void Hook_GLRenderbufferStorage(GLcontext context, GLenum target, GLenum fmt, GLsizei w, GLsizei h)
{
    struct V31Ctx *v;
    struct V31Rb *rb;
    ULONG pitch, bytes, off;

    if ((v = FbCtx(context, target, GL_RENDERBUFFER_EXT, "glRenderbufferStorageEXT")) == NULL)
        return;
    if ((rb = RbOf(v, v->rb_bound, FALSE)) == NULL)
    {
        Err(v->r, GL_INVALID_OPERATION, "glRenderbufferStorageEXT (renderbuffer 0)");
        return;
    }
    if (w < 1 || h < 1 || w > 2048 || h > 2048)
    {
        Err(v->r, GL_INVALID_VALUE, "glRenderbufferStorageEXT");
        return;
    }
    switch (fmt)
    {
        case GL_DEPTH_COMPONENT: case GL_DEPTH_COMPONENT16: case GL_DEPTH_COMPONENT24:
        case GL_DEPTH_COMPONENT32: case GL_DEPTH24_STENCIL8_EXT: case GL_STENCIL_INDEX:
        case GL_STENCIL_INDEX1_EXT: case GL_STENCIL_INDEX4_EXT: case GL_STENCIL_INDEX8_EXT:
        case GL_STENCIL_INDEX16_EXT: case GL_RGB: case GL_RGBA: case GL_RGB5: case GL_RGB8:
        case GL_RGBA4: case GL_RGB5_A1: case GL_RGBA8: case 3: case 4:
            break;
        default:
            Err(v->r, GL_INVALID_ENUM, "glRenderbufferStorageEXT");
            return;
    }
    RbStorageFree(v, rb);
    rb->fmt = fmt;
    rb->w = (ULONG) w;
    rb->h = (ULONG) h;
    rb->pitch = 0;
    if (IsZ16(fmt))
    {
        pitch = ((ULONG) w + 63) & ~63UL;
        bytes = pitch * (((ULONG) h + 15) & ~15UL) * 2;
        off = Heap_Alloc(&v->r->core, bytes, 4096);
        if (off == 0xffffffffUL)
        {
            Err(v->r, GL_OUT_OF_MEMORY, "glRenderbufferStorageEXT (texture heap full)");
            return;
        }
        rb->off = off;
        rb->pitch = pitch;
    }
    /* (the others are kept: the framebuffer says UNSUPPORTED) */
    {
        ULONG k;

        for (k = 0; k < V31_FBOS; k++)
            if (v->fb[k].name != 0 && v->fb[k].depth_rb == rb->name)
                FbChanged(v, v->fb[k].name);
    }
}

void Hook_GLGetRenderbufferParameteriv(GLcontext context, GLenum target, GLenum pname, GLint *params)
{
    struct V31Ctx *v;
    struct V31Rb *rb;

    if ((v = FbCtx(context, target, GL_RENDERBUFFER_EXT, "glGetRenderbufferParameterivEXT")) == NULL
        || params == NULL)
        return;
    if ((rb = RbOf(v, v->rb_bound, FALSE)) == NULL)
    {
        Err(v->r, GL_INVALID_OPERATION, "glGetRenderbufferParameterivEXT");
        return;
    }
    switch (pname)
    {
        case GL_RENDERBUFFER_WIDTH_EXT:             params[0] = (GLint) rb->w; break;
        case GL_RENDERBUFFER_HEIGHT_EXT:            params[0] = (GLint) rb->h; break;
        case GL_RENDERBUFFER_INTERNAL_FORMAT_EXT:   params[0] = (GLint) (rb->fmt ? rb->fmt : GL_RGBA); break;
        case GL_RENDERBUFFER_DEPTH_SIZE_EXT:        params[0] = IsZ16(rb->fmt) ? 16 : 0; break;
        case GL_RENDERBUFFER_RED_SIZE_EXT: case GL_RENDERBUFFER_GREEN_SIZE_EXT:
        case GL_RENDERBUFFER_BLUE_SIZE_EXT: case GL_RENDERBUFFER_ALPHA_SIZE_EXT:
        case GL_RENDERBUFFER_STENCIL_SIZE_EXT:      params[0] = 0; break;
        default:
            Err(v->r, GL_INVALID_ENUM, "glGetRenderbufferParameterivEXT");
            break;
    }
}

static struct V31Fb *FbBound(struct V31Ctx *v, const char *name)
{
    struct V31Fb *f;

    f = FbOf(v, v->fb_bound, FALSE);
    if (f == NULL)
        Err(v->r, GL_INVALID_OPERATION, name);      /* framebuffer 0: the window's */
    return f;
}

static void FbTexture(GLcontext context, GLenum target, GLenum attachment, GLenum textarget, GLuint tex,
                      GLint level, ULONG dims)
{
    struct V31Ctx *v;
    struct V31Fb *f;

    if ((v = FbCtx(context, target, GL_FRAMEBUFFER_EXT, "glFramebufferTextureEXT")) == NULL)
        return;
    if ((f = FbBound(v, "glFramebufferTextureEXT")) == NULL)
        return;
    if (level < 0 || (tex != 0 && level >= CORE_MAX_LEVELS))
    {
        Err(v->r, GL_INVALID_VALUE, "glFramebufferTextureEXT");
        return;
    }
    switch (attachment)
    {
        case GL_COLOR_ATTACHMENT0_EXT:
            f->tex = tex;
            f->level = (ULONG) level;
            f->tex_bad = (tex != 0 && (dims != 2 || textarget != GL_TEXTURE_2D)) ? 1UL : 0UL;
            break;
        case GL_DEPTH_ATTACHMENT_EXT:
        case GL_STENCIL_ATTACHMENT_EXT:
            if (tex != 0)
                f->other |= (attachment == GL_DEPTH_ATTACHMENT_EXT) ? 1UL : 2UL;
            else
                f->other &= ~((attachment == GL_DEPTH_ATTACHMENT_EXT) ? 1UL : 2UL);
            break;
        default:
            Err(v->r, GL_INVALID_ENUM, "glFramebufferTextureEXT (one colour attachment)");
            return;
    }
    FbChanged(v, f->name);
}

void Hook_GLFramebufferTexture1D(GLcontext context, GLenum target, GLenum attachment, GLenum textarget,
                                 GLuint tex, GLint level)
{
    FbTexture(context, target, attachment, textarget, tex, level, 1);
}

void Hook_GLFramebufferTexture2D(GLcontext context, GLenum target, GLenum attachment, GLenum textarget,
                                 GLuint tex, GLint level)
{
    FbTexture(context, target, attachment, textarget, tex, level, 2);
}

void Hook_GLFramebufferTexture3D(GLcontext context, GLenum target, GLenum attachment, GLenum textarget,
                                 GLuint tex, GLint level, GLint zoffset)
{
    (void) zoffset;
    FbTexture(context, target, attachment, textarget, tex, level, 3);
}

void Hook_GLFramebufferRenderbuffer(GLcontext context, GLenum target, GLenum attachment, GLenum rbtarget,
                                    GLuint name)
{
    struct V31Ctx *v;
    struct V31Fb *f;

    if ((v = FbCtx(context, target, GL_FRAMEBUFFER_EXT, "glFramebufferRenderbufferEXT")) == NULL)
        return;
    if ((f = FbBound(v, "glFramebufferRenderbufferEXT")) == NULL)
        return;
    if (rbtarget != GL_RENDERBUFFER_EXT || (name != 0 && RbOf(v, name, FALSE) == NULL))
    {
        Err(v->r, rbtarget != GL_RENDERBUFFER_EXT ? GL_INVALID_ENUM : GL_INVALID_OPERATION,
            "glFramebufferRenderbufferEXT");
        return;
    }
    switch (attachment)
    {
        case GL_DEPTH_ATTACHMENT_EXT:
            f->depth_rb = name;
            f->other &= ~1UL;
            break;
        case GL_COLOR_ATTACHMENT0_EXT:
            if (name != 0)
                f->other |= 4UL;        /* a colour renderbuffer: not yet */
            else
                f->other &= ~4UL;
            break;
        case GL_STENCIL_ATTACHMENT_EXT:
            if (name != 0)
                f->other |= 2UL;
            else
                f->other &= ~2UL;
            break;
        default:
            Err(v->r, GL_INVALID_ENUM, "glFramebufferRenderbufferEXT");
            return;
    }
    FbChanged(v, f->name);
}

GLenum Hook_GLCheckFramebufferStatus(GLcontext context, GLenum target)
{
    struct V31Ctx *v;
    struct V31Fb *f;

    if ((v = FbCtx(context, target, GL_FRAMEBUFFER_EXT, "glCheckFramebufferStatusEXT")) == NULL)
        return 0;
    f = FbOf(v, v->fb_bound, FALSE);
    return (f == NULL) ? GL_FRAMEBUFFER_COMPLETE_EXT : (GLenum) FbStatus(v, f);
}

void Hook_GLGetFramebufferAttachmentParameteriv(GLcontext context, GLenum target, GLenum attachment,
                                                GLenum pname, GLint *params)
{
    struct V31Ctx *v;
    struct V31Fb *f;
    ULONG type, name;

    if ((v = FbCtx(context, target, GL_FRAMEBUFFER_EXT, "glGetFramebufferAttachmentParameterivEXT")) == NULL
        || params == NULL)
        return;
    if ((f = FbBound(v, "glGetFramebufferAttachmentParameterivEXT")) == NULL)
        return;
    type = GL_NONE;
    name = 0;
    if (attachment == GL_COLOR_ATTACHMENT0_EXT && f->tex != 0)
    {
        type = GL_TEXTURE;
        name = f->tex;
    }
    else if (attachment == GL_DEPTH_ATTACHMENT_EXT && f->depth_rb != 0)
    {
        type = GL_RENDERBUFFER_EXT;
        name = f->depth_rb;
    }
    else if (attachment != GL_COLOR_ATTACHMENT0_EXT && attachment != GL_DEPTH_ATTACHMENT_EXT
             && attachment != GL_STENCIL_ATTACHMENT_EXT)
    {
        Err(v->r, GL_INVALID_ENUM, "glGetFramebufferAttachmentParameterivEXT");
        return;
    }
    switch (pname)
    {
        case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE_EXT:     params[0] = (GLint) type; break;
        case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME_EXT:     params[0] = (GLint) name; break;
        case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL_EXT:   params[0] = (type == GL_TEXTURE) ? (GLint) f->level : 0; break;
        case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE_EXT:
        case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_3D_ZOFFSET_EXT: params[0] = 0; break;
        default:
            Err(v->r, GL_INVALID_ENUM, "glGetFramebufferAttachmentParameterivEXT");
            break;
    }
}

static ULONG V31FbQuery(struct Rgl *r, GLenum pname, float *v)
{
    struct V31Ctx *x;

    x = V31Of(r, FALSE);
    switch (pname)
    {
        case GL_FRAMEBUFFER_BINDING_EXT:    v[0] = x ? (float) x->fb_bound : 0.0f; return 1;
        case GL_RENDERBUFFER_BINDING_EXT:   v[0] = x ? (float) x->rb_bound : 0.0f; return 1;
        case GL_MAX_COLOR_ATTACHMENTS_EXT:  v[0] = 1.0f; return 1;
        case GL_MAX_RENDERBUFFER_SIZE_EXT:  v[0] = 2048.0f; return 1;
    }
    return 0;
}

/* The context's end: the window's target back, the renderbuffers' memory */
static void FboFreeAll(struct Rgl *r)
{
    struct V31Ctx *v;
    ULONG i;

    if ((v = V31Of(r, FALSE)) == NULL)
        return;
    Core31_FboOff(&r->core);
    for (i = 0; i < V31_FBOS; i++)
        if (v->rb[i].name != 0)
            RbStorageFree(v, &v->rb[i]);
}

/* glGenerateMipmapEXT (slot 232): each level drawn from the one above on the
 * card -- the texture's level l + 1 the FBO's target, level l its base
 * (GL_TEXTURE_BASE_LEVEL), GL_LINEAR at the centre of each 2 x 2 block: the
 * box filter. Powers of two in a format the R200 draws into (as an FBO);
 * the fragment operations off for it (blending, the tests, fog, logic op,
 * stipple, clip planes, the colour mask) and every state put back. */
static const GLenum gm_caps[] = {
    GL_BLEND, GL_ALPHA_TEST, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_FOG, GL_SCISSOR_TEST,
    GL_COLOR_LOGIC_OP, GL_POLYGON_STIPPLE, GL_LIGHTING, GL_DITHER,
    GL_CLIP_PLANE0, GL_CLIP_PLANE1, GL_CLIP_PLANE2, GL_CLIP_PLANE3, GL_CLIP_PLANE4, GL_CLIP_PLANE5
};
#define GM_CAPS (sizeof(gm_caps) / sizeof(gm_caps[0]))

void Hook_GLGenerateMipmap(GLcontext context, GLenum target)
{
    struct V31Ctx *v;
    struct Core *c;
    struct CoreTex *t;
    struct PxState s;
    GLboolean on[GM_CAPS];
    GLint vp[4], base, minf, magf, fbtex;
    ULONG name, l, w, h, lw, lh, i, cmask, fbo_level;
    struct CoreTexLoad tl;

    if ((v = Ctx31(context)) == NULL)
        return;
    c = &v->r->core;
    if (IN_BEGIN(c))
    {
        Err(v->r, GL_INVALID_OPERATION, "glGenerateMipmapEXT");
        return;
    }
    if (target != GL_TEXTURE_2D)
    {
        Err(v->r, GL_INVALID_ENUM, "glGenerateMipmapEXT (2D only)");
        return;
    }
    name = c->x_route ? c->bound_2d[c->active_unit] : c->bound[c->active_unit];
    t = (name != 0) ? c->tex[name] : NULL;
    if (t == NULL || Core31_FboFormat(c, name, 0, &w, &h) == 0 || !t->pot)
    {
        Err(v->r, GL_INVALID_OPERATION, "glGenerateMipmapEXT (a texture the card draws into, powers of two)");
        return;
    }
    if (w == 1 && h == 1)
        return;
    Core_TexLoadBegin(c, &tl);
    /* the state it needs, and back afterwards */
    fbtex = (GLint) Core31_FboBound(c);
    fbo_level = 0;
    if (fbtex != 0)
    {
        ULONG k;

        for (k = 0; k < V31_FBOS; k++)
            if (v->fb[k].name != 0 && v->fb[k].name == v->fb_bound)
                fbo_level = v->fb[k].level;
    }
    for (i = 0; i < GM_CAPS; i++)
    {
        on[i] = MiniGLDispatchTable.GLIsEnabled(context, gm_caps[i]);
        if (on[i])
            MiniGLDispatchTable.MGLSetState(context, gm_caps[i], GL_FALSE);
    }
    cmask = c->color_mask;
    if (cmask != 0xf)
        MiniGLDispatchTable.GLColorMask(context, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    /* in the program's pixels, as glViewport takes it back below (the core's
     * are the back buffer's: supersampling, rglss.c) */
    MiniGLDispatchTable.GLGetIntegerv(context, GL_VIEWPORT, vp);
    base = (GLint) t->base_level;
    minf = (GLint) t->min_filter;
    magf = (GLint) t->mag_filter;
    for (l = 0; (w >> l) > 1 || (h >> l) > 1; l++)
    {
        lw = (w >> (l + 1)) ? (w >> (l + 1)) : 1;
        lh = (h >> (l + 1)) ? (h >> (l + 1)) : 1;
        t->levels |= 1UL << (l + 1);        /* its storage is there (powers of two: the chain) */
        if (Core31_FboOn(c, name, l + 1, 0xffffffffUL, 0) != GL_NO_ERROR)
        {
            t->levels &= ~(1UL << (l + 1));
            Err(v->r, GL_OUT_OF_MEMORY, "glGenerateMipmapEXT");
            break;
        }
        Arm31(v->r);
        MiniGLDispatchTable.GLViewport(context, 0, 0, (GLsizei) lw, (GLsizei) lh);
        PxBegin(v, name, GL_REPLACE, &s);
        MiniGLDispatchTable.GLTexParameteri(context, GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, (GLint) l);
        MiniGLDispatchTable.GLTexParameteri(context, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        MiniGLDispatchTable.GLTexParameteri(context, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        /* PxBegin's ortho is over the viewport: the level's pixels */
        PxQuad(context, 0.0f, 0.0f, (float) lw, (float) lh, 0.0f, 1.0f, 1.0f);
        MiniGLDispatchTable.GLTexParameteri(context, GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, base);
        MiniGLDispatchTable.GLTexParameteri(context, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minf);
        MiniGLDispatchTable.GLTexParameteri(context, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, magf);
        PxEnd(v, &s);
        Core31_FboOff(c);
    }
    if (fbtex != 0)
        FbApply(v);                         /* the program's framebuffer again */
    MiniGLDispatchTable.GLViewport(context, vp[0], vp[1], (GLsizei) vp[2], (GLsizei) vp[3]);
    if (cmask != 0xf)
        MiniGLDispatchTable.GLColorMask(context, (cmask & 1) ? GL_TRUE : GL_FALSE, (cmask & 2) ? GL_TRUE : GL_FALSE,
                                        (cmask & 4) ? GL_TRUE : GL_FALSE, (cmask & 8) ? GL_TRUE : GL_FALSE);
    for (i = GM_CAPS; i-- > 0; )
        if (on[i])
            MiniGLDispatchTable.MGLSetState(context, gm_caps[i], GL_TRUE);
    (void) fbo_level;
    if (Core_TexMipsEnd(c, &tl))
    {
        v->r->tex_back++;
        PortLost();
    }
    NOTE31(v->r, "glGenerateMipmapEXT", name);
}

/* --- M10: the accumulation buffer (256-257): the sums in fast RAM (core31.c),
 * GL_LOAD and GL_ACCUM read the colour buffer through the library's own
 * glReadPixels, GL_RETURN draws through glDrawPixels' way (above) with the
 * fragment operations GL does not apply to it off -- the scissor box and
 * the colour mask stay. Slow for a whole window (the card's memory read by
 * the CPU), quick for a scissored part; no accumulation buffer in an FBO. */
static const GLenum acc_caps[] = {
    GL_BLEND, GL_ALPHA_TEST, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_FOG, GL_COLOR_LOGIC_OP,
    GL_POLYGON_STIPPLE, GL_DITHER, GL_LIGHTING,
    GL_CLIP_PLANE0, GL_CLIP_PLANE1, GL_CLIP_PLANE2, GL_CLIP_PLANE3, GL_CLIP_PLANE4, GL_CLIP_PLANE5
};
#define ACC_CAPS (sizeof(acc_caps) / sizeof(acc_caps[0]))

void Hook_GLClearAccum(GLcontext context, GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_ClearAccum(&r->core, red, green, blue, alpha);
    NOTE31(r, "glClearAccum", 0);
}

static UBYTE AccByte(LONG v)
{
    if (v <= 0)
        return 0;
    if (v >= CORE31_ACC_ONE)
        return 255;
    return (UBYTE) ((v * 255 + CORE31_ACC_ONE / 2) / CORE31_ACC_ONE);
}

static WORD AccSat(LONG v)
{
    return (WORD) (v > 32767 ? 32767 : v < -32767 ? -32767 : v);
}

void Hook_GLAccum(GLcontext context, GLenum op, GLfloat value)
{
    struct V31Ctx *v;
    struct Core *c;
    struct CoreStore u;
    GLboolean on[ACC_CAPS];
    UBYTE *px;
    WORD *a, *row;
    ULONG w, h, i, n, k;
    LONG ax, ay, aw, ah, j, sv;
    float rp[4], zx, zy, f;
    ULONG rpv;

    if ((v = Ctx31(context)) == NULL)
        return;
    c = &v->r->core;
    if (IN_BEGIN(c) || Core31_FboBound(c) != 0)
    {
        Err(v->r, GL_INVALID_OPERATION, "glAccum");
        return;
    }
    if (op != GL_ACCUM && op != GL_LOAD && op != GL_RETURN && op != GL_MULT && op != GL_ADD)
    {
        Err(v->r, GL_INVALID_ENUM, "glAccum");
        return;
    }
    if ((a = Core31_AccumBuf(c, &w, &h)) == NULL || !Core31_AccumArea(c, &ax, &ay, &aw, &ah))
        return;
    n = (ULONG) aw * (ULONG) ah;
    sv = (LONG) (value * (float) CORE31_ACC_ONE + (value < 0.0f ? -0.5f : 0.5f));   /* value, fixed */
    if (op == GL_MULT || op == GL_ADD)
    {
        for (j = 0; j < ah; j++)
        {
            row = a + ((ULONG) (ay + j) * w + (ULONG) ax) * 4;
            for (i = 0; i < (ULONG) aw * 4; i++)
                row[i] = (op == GL_MULT) ? AccSat(((LONG) row[i] * sv) / CORE31_ACC_ONE)
                                         : AccSat((LONG) row[i] + sv);
        }
        NOTE31(v->r, "glAccum", op);
        return;
    }
    /* zeros for the read: refused (no memory, the card another program's), it
     * leaves px as it was, and what lay in memory went into the sums */
    px = (UBYTE *) AllocVec(n * 4, (op == GL_RETURN) ? MEMF_ANY : (MEMF_ANY | MEMF_CLEAR));
    if (px == NULL)
    {
        Err(v->r, GL_OUT_OF_MEMORY, "glAccum");
        return;
    }
    /* px is the library's: rows of aw pixels both ways. Up to 0.76 GL_LOAD and
     * GL_ACCUM read into it as the program's GL_PACK_ values said, past its
     * end with a row length or skips. */
    Core31_StorePlain(c, &u);
    if (op == GL_LOAD || op == GL_ACCUM)
    {
        MiniGLDispatchTable.GLReadPixels(context, ax, ay, aw, ah, GL_RGBA, GL_UNSIGNED_BYTE, px);
        for (j = 0; j < ah; j++)
        {
            row = a + ((ULONG) (ay + j) * w + (ULONG) ax) * 4;
            for (i = 0; i < (ULONG) aw * 4; i++)
            {
                k = (ULONG) j * (ULONG) aw * 4 + i;
                /* value x colour, the colour's byte as 0 .. 1 */
                f = value * (float) px[k] * ((float) CORE31_ACC_ONE / 255.0f);
                row[i] = AccSat((op == GL_LOAD ? 0L : (LONG) row[i])
                                + (LONG) (f < 0.0f ? f - 0.5f : f + 0.5f));
            }
        }
    }
    else
    {
        /* GL_RETURN: value x the sums into the colour buffer, clamped */
        for (j = 0; j < ah; j++)
        {
            row = a + ((ULONG) (ay + j) * w + (ULONG) ax) * 4;
            for (i = 0; i < (ULONG) aw * 4; i++)
                px[(ULONG) j * (ULONG) aw * 4 + i] = AccByte(((LONG) row[i] * sv) / CORE31_ACC_ONE);
        }
        for (k = 0; k < ACC_CAPS; k++)
        {
            on[k] = MiniGLDispatchTable.GLIsEnabled(context, acc_caps[k]);
            if (on[k])
                MiniGLDispatchTable.MGLSetState(context, acc_caps[k], GL_FALSE);
        }
        for (k = 0; k < 4; k++)
            rp[k] = v->rp[k];
        rpv = v->rp_valid;
        zx = v->zoom_x;
        zy = v->zoom_y;
        v->rp[0] = (float) ax;          /* window coordinates, depth 0 */
        v->rp[1] = (float) ay;
        v->rp[2] = 0.0f;
        v->rp[3] = 1.0f;
        v->rp_valid = 1;
        v->zoom_x = v->zoom_y = 1.0f;
        Hook_GLDrawPixels(context, aw, ah, GL_RGBA, GL_UNSIGNED_BYTE, px);
        for (k = 0; k < 4; k++)
            v->rp[k] = rp[k];
        v->rp_valid = rpv;
        v->zoom_x = zx;
        v->zoom_y = zy;
        for (k = ACC_CAPS; k-- > 0; )
            if (on[k])
                MiniGLDispatchTable.MGLSetState(context, acc_caps[k], GL_TRUE);
    }
    Core31_StoreBack(c, &u);
    FreeVec(px);
    NOTE31(v->r, "glAccum", op);
}

/* --- M9: vertex blending and the matrix palette (slots 237-251, core31.c) ---------
 * The calls set the core's state; the weight and matrix index arrays are
 * kept here (into an array buffer bound as glWeightPointerARB was called,
 * as M2's arrays are). While blending is on, the task's table sends
 * glBegin, the vertices, glEnd and the array draws through the collector
 * (V31_Aim, called at the end of rgltable.c's Aim): each vertex packed by
 * the core into fast RAM with its weights and indices noted, the packets
 * written at the end. An array draw takes its elements one by one
 * (Core_ArrayElement), each with its weights and indices from the arrays.
 * RadeonGLBlendProbe (read at a context's first M9 call): core31.c. */


/* a decimal environment variable, def when unset (cardwait.c's EnvNum) */
static ULONG VbEnvNum(const char *name, ULONG def)
{
    char s[16];
    ULONG n;
    ULONG i;

    if (GetVar((STRPTR) name, (STRPTR) s, sizeof(s), 0) <= 0)
        return def;
    for (i = 0, n = 0; s[i] >= '0' && s[i] <= '9'; i++)
        n = n * 10 + (ULONG) (s[i] - '0');
    return i > 0 ? n : def;
}

/* glEnableClientState / glDisableClientState: M9's two arrays here, the
 * rest rgl.c's. In the task's table only from its first M9 call (VbArm):
 * GLQuake switches arrays around every batch: MEASURED 2026-12-12 on
 * Hamiller, M9 with these two and glMatrixMode wrapped in front of rgl.c's
 * hooks for every program made GLQuake 0.78 % slower (ab-v31m9), the same
 * build without the wrappers +0.12 %, noise (ab-v31m9nw). glMatrixMode
 * (about 11 calls a frame) stays wrapped. A program that enables an M9
 * array before any other M9 call gets GL_INVALID_ENUM for it (the pointer
 * call comes first in practice). */
static void V31_GLEnableClientState(GLcontext context, GLenum cap)
{
    if (context != NULL && Core31_VbArray(&((struct Rgl *) context)->core, cap, 1))
        return;
    MiniGLDispatchTable.GLEnableClientState(context, cap);
}

static void V31_GLDisableClientState(GLcontext context, GLenum cap)
{
    if (context != NULL && Core31_VbArray(&((struct Rgl *) context)->core, cap, 0))
        return;
    MiniGLDispatchTable.GLDisableClientState(context, cap);
}

/* A context's first M9 call: the table follows its state from now on
 * (rgltable.c), the client-state slots here, the probe switch read */
static struct V31Ctx *VbArm(struct Rgl *r)
{
    struct V31Ctx *v;
    MGLDispatchTable *t;

    v = V31Of(r, TRUE);
    if (v != NULL && !v->vb_armed)
    {
        v->vb_armed = 1;
        Core31_VbProbe(&r->core, VbEnvNum("RadeonGLBlendProbe", 0));
        Rgltab_Arm(&r->core);
        if ((t = Shell_TaskTable()) != NULL)
        {
            t->GLEnableClientState = V31_GLEnableClientState;
            t->GLDisableClientState = V31_GLDisableClientState;
        }
    }
    return v;
}

/* Component k of an array or call's weights as a float: GL 1.2 table 2.6
 * (the signed types (2c + 1) / (2^b - 1)) */
static float VbComp(ULONG type, const UBYTE *p, ULONG k)
{
    switch (type)
    {
        case GL_BYTE:           return (2.0f * (float) ((const BYTE *) p)[k] + 1.0f) / 255.0f;
        case GL_UNSIGNED_BYTE:  return (float) p[k] / 255.0f;
        case GL_SHORT:          return (2.0f * (float) ((const WORD *) (const void *) p)[k] + 1.0f) / 65535.0f;
        case GL_UNSIGNED_SHORT: return (float) ((const UWORD *) (const void *) p)[k] / 65535.0f;
        case GL_INT:            return (float) ((2.0 * (double) ((const LONG *) (const void *) p)[k] + 1.0)
                                                / 4294967295.0);
        case GL_UNSIGNED_INT:   return (float) ((double) ((const ULONG *) (const void *) p)[k] / 4294967295.0);
        case GL_DOUBLE:         return (float) ((const double *) (const void *) p)[k];
    }
    return ((const float *) (const void *) p)[k];
}

static ULONG VbTypeBytes(ULONG type)
{
    switch (type)
    {
        case GL_BYTE:
        case GL_UNSIGNED_BYTE:  return 1;
        case GL_SHORT:
        case GL_UNSIGNED_SHORT: return 2;
        case GL_INT:
        case GL_UNSIGNED_INT:
        case GL_FLOAT:          return 4;
        case GL_DOUBLE:         return 8;
    }
    return 0;
}

static void VbWeights(GLcontext context, GLint size, ULONG type, const void *p)
{
    struct Rgl *r;
    float w[CORE31_VB_UNITS];
    ULONG k;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    (void) VbArm(r);
    for (k = 0; k < CORE31_VB_UNITS; k++)
        w[k] = (p != NULL && size > 0 && k < (ULONG) size) ? VbComp(type, (const UBYTE *) p, k) : 0.0f;
    Core31_Weights(&r->core, size, w);
    NOTE31(r, "glWeight*vARB", size);
}

void Hook_GLWeightbvARB(GLcontext context, GLint size, const GLbyte *weights)
{
    VbWeights(context, size, GL_BYTE, weights);
}

void Hook_GLWeightsvARB(GLcontext context, GLint size, const GLshort *weights)
{
    VbWeights(context, size, GL_SHORT, weights);
}

void Hook_GLWeightivARB(GLcontext context, GLint size, const GLint *weights)
{
    VbWeights(context, size, GL_INT, weights);
}

void Hook_GLWeightfvARB(GLcontext context, GLint size, const GLfloat *weights)
{
    VbWeights(context, size, GL_FLOAT, weights);
}

void Hook_GLWeightdvARB(GLcontext context, GLint size, const GLdouble *weights)
{
    VbWeights(context, size, GL_DOUBLE, weights);
}

void Hook_GLWeightubvARB(GLcontext context, GLint size, const GLubyte *weights)
{
    VbWeights(context, size, GL_UNSIGNED_BYTE, weights);
}

void Hook_GLWeightusvARB(GLcontext context, GLint size, const GLushort *weights)
{
    VbWeights(context, size, GL_UNSIGNED_SHORT, weights);
}

void Hook_GLWeightuivARB(GLcontext context, GLint size, const GLuint *weights)
{
    VbWeights(context, size, GL_UNSIGNED_INT, weights);
}

void Hook_GLVertexBlendARB(GLcontext context, GLint count)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    (void) VbArm(r);
    Core31_VertexBlend(&r->core, count);
    NOTE31(r, "glVertexBlendARB", count);
}

void Hook_GLCurrentPaletteMatrixARB(GLcontext context, GLint index)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    (void) VbArm(r);
    Core31_CurrentPalette(&r->core, index);
    NOTE31(r, "glCurrentPaletteMatrixARB", index);
}

static void VbIndices(GLcontext context, GLint size, ULONG type, const void *p)
{
    struct Rgl *r;
    ULONG ix[CORE31_VB_UNITS];
    ULONG k;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    (void) VbArm(r);
    for (k = 0; k < CORE31_VB_UNITS; k++)
    {
        ix[k] = 0;
        if (p != NULL && size > 0 && k < (ULONG) size)
            ix[k] = (type == GL_UNSIGNED_BYTE) ? ((const UBYTE *) p)[k]
                  : (type == GL_UNSIGNED_SHORT) ? ((const UWORD *) p)[k] : ((const ULONG *) p)[k];
    }
    Core31_MatrixIndices(&r->core, size, ix);
    NOTE31(r, "glMatrixIndex*vARB", size);
}

void Hook_GLMatrixIndexubvARB(GLcontext context, GLint size, const GLubyte *indices)
{
    VbIndices(context, size, GL_UNSIGNED_BYTE, indices);
}

void Hook_GLMatrixIndexusvARB(GLcontext context, GLint size, const GLushort *indices)
{
    VbIndices(context, size, GL_UNSIGNED_SHORT, indices);
}

void Hook_GLMatrixIndexuivARB(GLcontext context, GLint size, const GLuint *indices)
{
    VbIndices(context, size, GL_UNSIGNED_INT, indices);
}

/* glWeightPointerARB, glMatrixIndexPointerARB: size 1..4, their types */
static void VbPointer(GLcontext context, struct V31Arr *(*which)(struct V31Ctx *), GLint size, GLenum type,
                      GLsizei stride, const GLvoid *p, ULONG index)
{
    struct Rgl *r;
    struct V31Ctx *v;
    struct V31Arr *a;
    ULONG ok;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    if ((v = VbArm(r)) == NULL)
    {
        Core_Error(&r->core, GL_OUT_OF_MEMORY);
        return;
    }
    if (size < 1 || size > CORE31_VB_UNITS || stride < 0)
    {
        Core_Error(&r->core, GL_INVALID_VALUE);
        return;
    }
    ok = index ? (type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_SHORT || type == GL_UNSIGNED_INT)
               : (VbTypeBytes(type) != 0);
    if (!ok)
    {
        Core_Error(&r->core, GL_INVALID_ENUM);
        return;
    }
    a = which(v);
    a->size = size;
    a->type = type;
    a->stride = stride;
    a->off = (ULONG) p;
    a->buf = v->bind_array;             /* into the array buffer bound now (M2) */
}

static struct V31Arr *VbWa(struct V31Ctx *v)
{
    return &v->vb_wa;
}

static struct V31Arr *VbMa(struct V31Ctx *v)
{
    return &v->vb_ma;
}

void Hook_GLWeightPointerARB(GLcontext context, GLint size, GLenum type, GLsizei stride, const GLvoid *pointer)
{
    VbPointer(context, VbWa, size, type, stride, pointer, 0);
}

void Hook_GLMatrixIndexPointerARB(GLcontext context, GLint size, GLenum type, GLsizei stride,
                                  const GLvoid *pointer)
{
    VbPointer(context, VbMa, size, type, stride, pointer, 1);
}

/* glMatrixMode: MODELVIEWn_ARB and the palette here (core31.c), the rest
 * rgl.c's (renamed alone) */
void Hook_GLMatrixMode(GLcontext context, GLenum mode)
{
    struct Rgl *r;

    /* 2026-12-13: the core's modes before any v31 call: no M9 stack to
     * bring home (core31.c makes none without one) */
    if (!core31_tab_used && mode >= GL_MODELVIEW && mode <= GL_TEXTURE)
    {
        RglHook_GLMatrixMode(context, mode);
        return;
    }
    r = (struct Rgl *) context;
    if (r != NULL && Core31_VbMatrixMode(&r->core, mode))
    {
        (void) VbArm(r);
        NOTE31(r, "glMatrixMode", mode);
        return;
    }
    RglHook_GLMatrixMode(context, mode);
}

/* The arrays' glGet values (0: not theirs) */
static ULONG VbArrQuery(struct Rgl *r, GLenum pname, float *v)
{
    struct V31Ctx *x;
    struct V31Arr *a;

    x = V31Of(r, FALSE);
    switch (pname)
    {
        case GL_WEIGHT_ARRAY_ARB:
        case GL_MATRIX_INDEX_ARRAY_ARB:
            v[0] = (float) Core31_VbArrayOn(&r->core, pname);
            return 1;
        case GL_WEIGHT_ARRAY_SIZE_ARB:
        case GL_WEIGHT_ARRAY_TYPE_ARB:
        case GL_WEIGHT_ARRAY_STRIDE_ARB:
            a = (x != NULL) ? &x->vb_wa : NULL;
            v[0] = (pname == GL_WEIGHT_ARRAY_SIZE_ARB) ? (float) (a ? a->size : 0)
                 : (pname == GL_WEIGHT_ARRAY_TYPE_ARB) ? (float) ((a && a->type) ? a->type : GL_FLOAT)
                 : (float) (a ? a->stride : 0);
            return 1;
        case GL_MATRIX_INDEX_ARRAY_SIZE_ARB:
        case GL_MATRIX_INDEX_ARRAY_TYPE_ARB:
        case GL_MATRIX_INDEX_ARRAY_STRIDE_ARB:
            a = (x != NULL) ? &x->vb_ma : NULL;
            v[0] = (pname == GL_MATRIX_INDEX_ARRAY_SIZE_ARB) ? (float) (a ? a->size : 0)
                 : (pname == GL_MATRIX_INDEX_ARRAY_TYPE_ARB) ? (float) ((a && a->type) ? a->type : GL_UNSIGNED_BYTE)
                 : (float) (a ? a->stride : 0);
            return 1;
    }
    return Core31_VbQuery(&r->core, pname, v);
}

/* --- the collector's slots ---------------------------------------------------- */

static void Vb_GLBegin(GLcontext context, GLenum mode)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    V31_Prep(r, mode);
    Core31_VbBegin(&r->core, mode);
    if (!IN_BEGIN(&r->core))
        V31_Post(r);                    /* refused: no glEnd follows for it */
}

static void Vb_GLEnd(GLcontext context)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    if (!IN_BEGIN(&r->core))
    {
        Core_Error(&r->core, GL_INVALID_OPERATION);
        return;
    }
    Core31_VbEnd(&r->core);
    V31_Post(r);
}

static void Vb_GLVertex4f(GLcontext context, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    if (context != NULL)
        Core31_VbRoom(&((struct Rgl *) context)->core, NULL, NULL);
    MiniGLDispatchTable.GLVertex4f(context, x, y, z, w);
}

static void Vb_GLVertex2fv(GLcontext context, GLfloat *v)
{
    if (context != NULL)
        Core31_VbRoom(&((struct Rgl *) context)->core, NULL, NULL);
    MiniGLDispatchTable.GLVertex2fv(context, v);
}

static void Vb_GLVertex3fv(GLcontext context, GLfloat *v)
{
    if (context != NULL)
        Core31_VbRoom(&((struct Rgl *) context)->core, NULL, NULL);
    MiniGLDispatchTable.GLVertex3fv(context, v);
}

static void Vb_GLVertex4fv(GLcontext context, GLfloat *v)
{
    if (context != NULL)
        Core31_VbRoom(&((struct Rgl *) context)->core, NULL, NULL);
    MiniGLDispatchTable.GLVertex4fv(context, v);
}

/* Element i: its weights and indices from the arrays (when on), then the
 * core's glArrayElement into the collector */
static void VbElement(struct Rgl *r, struct V31Ctx *v, ULONG i)
{
    struct Core *c;
    const UBYTE *p;
    float in[CORE31_VB_UNITS], w[CORE31_VB_UNITS];
    ULONG ix[CORE31_VB_UNITS];
    const float *wp;
    const ULONG *ip;
    ULONG k, n, stride;

    c = &r->core;
    wp = NULL;
    ip = NULL;
    if (v != NULL && Core31_VbArrayOn(c, GL_WEIGHT_ARRAY_ARB) && v->vb_wa.size > 0)
    {
        n = (ULONG) v->vb_wa.size;
        stride = v->vb_wa.stride ? (ULONG) v->vb_wa.stride : n * VbTypeBytes(v->vb_wa.type);
        p = (const UBYTE *) ArrAddr(v, &v->vb_wa) + i * stride;
        for (k = 0; k < n; k++)
            in[k] = VbComp(v->vb_wa.type, p, k);
        Core31_VbWeightsOf(c, n, in, w);
        wp = w;
    }
    if (v != NULL && Core31_VbArrayOn(c, GL_MATRIX_INDEX_ARRAY_ARB) && v->vb_ma.size > 0)
    {
        n = (ULONG) v->vb_ma.size;
        stride = v->vb_ma.stride ? (ULONG) v->vb_ma.stride : n * VbTypeBytes(v->vb_ma.type);
        p = (const UBYTE *) ArrAddr(v, &v->vb_ma) + i * stride;
        for (k = 0; k < CORE31_VB_UNITS; k++)
            ix[k] = (k >= n) ? 0UL
                  : (v->vb_ma.type == GL_UNSIGNED_BYTE) ? p[k]
                  : (v->vb_ma.type == GL_UNSIGNED_SHORT) ? ((const UWORD *) (const void *) p)[k]
                  : ((const ULONG *) (const void *) p)[k];
        ip = ix;
    }
    /* the edge flag before the vertex is noted (Core_ArrayElement's comes after) */
    if (c->ea.enabled)
        Core_EdgeFlag(c, c->ea.ptr[i * (c->ea.stride ? (ULONG) c->ea.stride : 1UL)]);
    Core31_VbRoom(c, wp, ip);
    Core_ArrayElement(c, (LONG) i);
}

CORE_FILL(V31_Fill1, 92)

static void Vb_GLArrayElement(GLcontext context, GLint i)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    if (IN_BEGIN(&r->core) && i >= 0)
        VbElement(r, V31Of(r, FALSE), (ULONG) i);
    else
        MiniGLDispatchTable.GLArrayElement(context, i);
}

static void Vb_GLDrawArrays(GLcontext context, GLenum mode, GLint first, GLsizei count)
{
    struct Rgl *r;
    struct V31Ctx *v;
    LONG i;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    if (count < 0 || first < 0)
    {
        Core_Error(&r->core, GL_INVALID_VALUE);
        return;
    }
    if (IN_BEGIN(&r->core))
    {
        Core_Error(&r->core, GL_INVALID_OPERATION);
        return;
    }
    v = V31Of(r, FALSE);
    V31_Prep(r, mode);
    Core31_VbBegin(&r->core, mode);
    if (IN_BEGIN(&r->core))
    {
        for (i = 0; i < count; i++)
            VbElement(r, v, (ULONG) (first + i));
        Core31_VbEnd(&r->core);
    }
    V31_Post(r);
}

static void Vb_GLMultiDrawArrays(GLcontext context, GLenum mode, const GLint *first, const GLsizei *count,
                                 GLsizei primcount)
{
    LONG k;

    if (context == NULL || first == NULL || count == NULL)
        return;
    if (primcount < 0)
    {
        Core_Error(&((struct Rgl *) context)->core, GL_INVALID_VALUE);
        return;
    }
    for (k = 0; k < primcount; k++)
        Vb_GLDrawArrays(context, mode, first[k], count[k]);
}

CORE_FILL(V31_Fill2, 6)

static void Vb_GLDrawElements(GLcontext context, GLenum mode, GLsizei count, GLenum type,
                              const GLvoid *indices)
{
    struct Rgl *r;
    struct V31Ctx *v;
    struct V31Buf *b;
    const UBYTE *ip;
    ULONG n, k, idx;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    n = IndexBytes(type);
    if (count < 0)
    {
        Core_Error(&r->core, GL_INVALID_VALUE);
        return;
    }
    if (n == 0)
    {
        Core_Error(&r->core, GL_INVALID_ENUM);
        return;
    }
    if (IN_BEGIN(&r->core))
    {
        Core_Error(&r->core, GL_INVALID_OPERATION);
        return;
    }
    v = V31Of(r, FALSE);
    ip = (const UBYTE *) indices;
    if (v != NULL && v->bind_element != 0)
    {
        /* M2: the offset into the element array buffer */
        b = FindBuf(v, v->bind_element);
        if (b == NULL || b->data == NULL || (ULONG) indices + (ULONG) count * n > b->size)
        {
            Core_Error(&r->core, GL_INVALID_OPERATION);
            return;
        }
        ip = b->data + (ULONG) indices;
    }
    if (ip == NULL)
        return;
    V31_Prep(r, mode);
    Core31_VbBegin(&r->core, mode);
    if (IN_BEGIN(&r->core))
    {
        for (k = 0; k < (ULONG) count; k++)
        {
            idx = (n == 1) ? ip[k] : (n == 2) ? ((const UWORD *) (const void *) ip)[k]
                : ((const ULONG *) (const void *) ip)[k];
            VbElement(r, v, idx);
        }
        Core31_VbEnd(&r->core);
    }
    V31_Post(r);
}

/* --- r and the two-coordinate calls, 2026-12-23 --------------------------------
 * GL: glTexCoord2f and glMultiTexCoord2f set r to 0. rgl.c's hooks (GLQuake's
 * every vertex) leave it, so an earlier glTexCoord3f's r went on into a cube
 * map's or 3D texture's lookup (GLBench tnl.blend.4.cube4). Nothing else
 * reads r: from the first glEnable of such a target on, the task's table
 * has these, to the context's end. (With the target off again they stay: a
 * glTexCoord3f, then a glTexCoord2f, must leave r at 0 for the next glEnable.)
 * V31_TexR, at this file's end, decides. */

static void R_GLTexCoord2f(GLcontext context, GLfloat s, GLfloat t)
{
    MiniGLDispatchTable.GLTexCoord2f(context, s, t);
    if (context != NULL)
        ((struct Core *) context)->cur_r[0] = 0.0f;
}

static void R_GLTexCoord2fv(GLcontext context, GLfloat *v)
{
    MiniGLDispatchTable.GLTexCoord2fv(context, v);
    if (context != NULL)
        ((struct Core *) context)->cur_r[0] = 0.0f;
}

static void R_GLMultiTexCoord2fARB(GLcontext context, GLenum unit, GLfloat s, GLfloat t)
{
    MiniGLDispatchTable.GLMultiTexCoord2fARB(context, unit, s, t);
    if (context != NULL && unit - GL_TEXTURE0_ARB < CORE_UNITS)
        ((struct Core *) context)->cur_r[unit - GL_TEXTURE0_ARB] = 0.0f;
}

static void R_GLMultiTexCoord2fvARB(GLcontext context, GLenum unit, GLfloat *v)
{
    MiniGLDispatchTable.GLMultiTexCoord2fvARB(context, unit, v);
    if (context != NULL && unit - GL_TEXTURE0_ARB < CORE_UNITS)
        ((struct Core *) context)->cur_r[unit - GL_TEXTURE0_ARB] = 0.0f;
}

/* (noinline: what follows here keeps its place, AutoDraw below was measured) */
static __attribute__((noinline)) void TexRSlots(struct Core *c)
{
    struct V31Ctx *v;

    v = V31Of((struct Rgl *) c, TRUE);
    if (v == NULL || v->tex_r)
        return;
    v->tex_r = 1;
    core31_tab_used = 1;                /* rgltable.c asks V31_Want from now on */
    if (((struct Rgl *) c)->tab_armed)
        Rgltab_TableReset((struct Rgl *) c);
    else
        Rgltab_Arm(c);
}

static void AimR(MGLDispatchTable *t, ULONG want)
{
    if (want & TAB_R)
    {
        t->GLTexCoord2f = R_GLTexCoord2f;
        t->GLTexCoord2fv = R_GLTexCoord2fv;
        t->GLMultiTexCoord2fARB = R_GLMultiTexCoord2fARB;
        t->GLMultiTexCoord2fvARB = R_GLMultiTexCoord2fvARB;
    }
    else if (t->GLTexCoord2f == R_GLTexCoord2f)
    {
        t->GLTexCoord2f = MiniGLDispatchTable.GLTexCoord2f;
        t->GLTexCoord2fv = MiniGLDispatchTable.GLTexCoord2fv;
        t->GLMultiTexCoord2fARB = MiniGLDispatchTable.GLMultiTexCoord2fARB;
        t->GLMultiTexCoord2fvARB = MiniGLDispatchTable.GLMultiTexCoord2fvARB;
    }
}

/* --- M9 in display lists, 2026-12-23 --------------------------------------------
 * rgldlist.c's recorders know the 29.1 calls. The weights, the matrix
 * indices, glVertexBlendARB and glCurrentPaletteMatrixARB went past them
 * and ran once, at the compile (GLBench tnl.blend.2.list): recorded here,
 * weights and indices as floats, and the replay sends a blended glBegin,
 * its vertices and glEnd through the collector (V31_Replay). */

/* the indices as recorded (exact: 0..GL_MAX_PALETTE_MATRICES_ARB - 1) */
static void VbIndicesF(GLcontext context, GLenum size, GLfloat *v)
{
    ULONG ix[CORE31_VB_UNITS];
    ULONG k;

    for (k = 0; k < CORE31_VB_UNITS; k++)
        ix[k] = (k < (ULONG) size) ? (ULONG) v[k] : 0UL;
    VbIndices(context, (GLint) size, GL_UNSIGNED_INT, ix);
}

static ULONG VbCount(GLint size)
{
    return (size > 0 && size <= CORE31_VB_UNITS) ? (ULONG) size : 0UL;    /* else the error, at replay */
}

static void RecWeights(GLcontext x, GLint size, ULONG type, const void *p)
{
    GLfloat w[CORE31_VB_UNITS];
    ULONG k, n;

    if (x == NULL)
        return;
    n = (p != NULL) ? VbCount(size) : 0UL;
    for (k = 0; k < CORE31_VB_UNITS; k++)
        w[k] = (k < n) ? VbComp(type, (const UBYTE *) p, k) : 0.0f;
    if (Rgldl_RecFv(x, (APTR) MiniGLDispatchTable.GLWeightfvARB, (ULONG) size, w, CORE31_VB_UNITS))
        VbWeights(x, size, GL_FLOAT, w);
}

static void RecIndices(GLcontext x, GLint size, ULONG type, const void *p)
{
    GLfloat w[CORE31_VB_UNITS];
    ULONG k, n;

    if (x == NULL)
        return;
    n = (p != NULL) ? VbCount(size) : 0UL;
    for (k = 0; k < CORE31_VB_UNITS; k++)
        w[k] = (k >= n) ? 0.0f
             : (type == GL_UNSIGNED_BYTE) ? (float) ((const UBYTE *) p)[k]
             : (type == GL_UNSIGNED_SHORT) ? (float) ((const UWORD *) p)[k] : (float) ((const ULONG *) p)[k];
    if (Rgldl_RecFv(x, (APTR) VbIndicesF, (ULONG) size, w, CORE31_VB_UNITS))
        VbIndicesF(x, (GLenum) size, w);
}

static void Rec31_GLWeightbvARB(GLcontext x, GLint n, const GLbyte *w)    { RecWeights(x, n, GL_BYTE, w); }
static void Rec31_GLWeightsvARB(GLcontext x, GLint n, const GLshort *w)   { RecWeights(x, n, GL_SHORT, w); }
static void Rec31_GLWeightivARB(GLcontext x, GLint n, const GLint *w)     { RecWeights(x, n, GL_INT, w); }
static void Rec31_GLWeightfvARB(GLcontext x, GLint n, const GLfloat *w)   { RecWeights(x, n, GL_FLOAT, w); }
static void Rec31_GLWeightdvARB(GLcontext x, GLint n, const GLdouble *w)  { RecWeights(x, n, GL_DOUBLE, w); }
static void Rec31_GLWeightubvARB(GLcontext x, GLint n, const GLubyte *w)  { RecWeights(x, n, GL_UNSIGNED_BYTE, w); }
static void Rec31_GLWeightusvARB(GLcontext x, GLint n, const GLushort *w) { RecWeights(x, n, GL_UNSIGNED_SHORT, w); }
static void Rec31_GLWeightuivARB(GLcontext x, GLint n, const GLuint *w)   { RecWeights(x, n, GL_UNSIGNED_INT, w); }
static void Rec31_GLMatrixIndexubvARB(GLcontext x, GLint n, const GLubyte *i)  { RecIndices(x, n, GL_UNSIGNED_BYTE, i); }
static void Rec31_GLMatrixIndexusvARB(GLcontext x, GLint n, const GLushort *i) { RecIndices(x, n, GL_UNSIGNED_SHORT, i); }
static void Rec31_GLMatrixIndexuivARB(GLcontext x, GLint n, const GLuint *i)   { RecIndices(x, n, GL_UNSIGNED_INT, i); }

static void Rec31_GLVertexBlendARB(GLcontext x, GLint count)
{
    if (x != NULL && Rgldl_RecU(x, (APTR) MiniGLDispatchTable.GLVertexBlendARB, (ULONG) count))
        MiniGLDispatchTable.GLVertexBlendARB(x, count);
}

static void Rec31_GLCurrentPaletteMatrixARB(GLcontext x, GLint index)
{
    if (x != NULL && Rgldl_RecU(x, (APTR) MiniGLDispatchTable.GLCurrentPaletteMatrixARB, (ULONG) index))
        MiniGLDispatchTable.GLCurrentPaletteMatrixARB(x, index);
}

/* the recorders into the task's table, or the library's own back */
static void Swap31(MGLDispatchTable *t, BOOL in)
{
#define SW31(name) t->name = in ? Rec31_##name : MiniGLDispatchTable.name
    SW31(GLWeightbvARB);
    SW31(GLWeightsvARB);
    SW31(GLWeightivARB);
    SW31(GLWeightfvARB);
    SW31(GLWeightdvARB);
    SW31(GLWeightubvARB);
    SW31(GLWeightusvARB);
    SW31(GLWeightuivARB);
    SW31(GLMatrixIndexubvARB);
    SW31(GLMatrixIndexusvARB);
    SW31(GLMatrixIndexuivARB);
    SW31(GLVertexBlendARB);
    SW31(GLCurrentPaletteMatrixARB);
#undef SW31
}

void FixHook_GLNewList(GLcontext context, GLuint list, GLenum mode);    /* rgldlfix.c */
void RglHook_GLEndList(GLcontext context);                              /* rgldlist.c */

void Hook_GLNewList(GLcontext context, GLuint list, GLenum mode)
{
    MGLDispatchTable *t;

    FixHook_GLNewList(context, list, mode);
    if (context != NULL && Rgldl_Recording((struct Rgl *) context) && (t = Shell_TaskTable()) != NULL)
        Swap31(t, TRUE);
}

/* (a recorder left in a table -- the context gone while it made a list --
 * records nothing and runs the call) */
void Hook_GLEndList(GLcontext context)
{
    MGLDispatchTable *t;

    if (context != NULL && Rgldl_Recording((struct Rgl *) context) && (t = Shell_TaskTable()) != NULL)
        Swap31(t, FALSE);
    RglHook_GLEndList(context);
}

/* a list's glBegin and glEnd while Core31_Active (a framebuffer object bound,
 * the logic op, a point sprite ...): as the table's X31 group sends them
 * (rgltable.c) */
static void X_GLBegin(GLcontext context, GLenum mode)
{
    V31_Prep((struct Rgl *) context, mode);
    Rgltab_GLBegin(context, mode);
}

static void X_GLEnd(GLcontext context)
{
    Rgltab_GLEnd(context);
    V31_Post((struct Rgl *) context);
}

APTR V31_Replay(GLcontext x, APTR fn)
{
    struct Core *c;

    c = (struct Core *) x;
    if (fn == (APTR) MiniGLDispatchTable.GLTexCoord2f)
        return (APTR) R_GLTexCoord2f;
    if (fn == (APTR) MiniGLDispatchTable.GLMultiTexCoord2fARB)
        return (APTR) R_GLMultiTexCoord2fARB;
    if (fn != (APTR) MiniGLDispatchTable.GLVertex4f && fn != (APTR) Rgltab_GLBegin && fn != (APTR) Rgltab_GLEnd)
        return fn;
    if (c == NULL)
        return fn;
    if (!Core31_VbOn(c) || VProg_Enabled(c))    /* (a vertex program replaces the blend) */
    {
        /* (2026-12-27: Sprite_Active alone up to 0.76, a framebuffer object
         * got a list's draws upside down) */
        if (fn == (APTR) MiniGLDispatchTable.GLVertex4f || !Core31_Active(c))
            return fn;
        return (fn == (APTR) Rgltab_GLBegin) ? (APTR) X_GLBegin : (APTR) X_GLEnd;
    }
    return (fn == (APTR) Rgltab_GLBegin) ? (APTR) Vb_GLBegin
         : (fn == (APTR) Rgltab_GLEnd) ? (APTR) Vb_GLEnd : (APTR) Vb_GLVertex4f;
}

/* --- glDrawElements without a lock (src/core/autolock.c), 2026-12-27 -----------------
 * The hook takes the lock for the one draw and sends it on as the table
 * would have. It stands in a task's table only until one of its contexts
 * locks arrays itself: a program that does knows what it draws, and its
 * locked draws (GLQuake's hottest call) meet not one compare more than up to
 * 0.76. When that context ends the hook is back. */

/* (noinline: in the hook it saves its registers before the first compare) */
static __attribute__((noinline)) void AutoDraw(struct Rgl *r, GLenum mode, GLsizei count, GLenum type,
                                               const GLvoid *indices)
{
    struct CoreAuto a;
    ULONG own;

    if (r == NULL)
        return;
    own = Core_AutoElements(&r->core, &a, mode, (LONG) count, type, indices);
    if (r->tab_table != NULL && (r->tab_hooks & ~TAB_VERTEX) != 0)
        Rgltab_DrawElementsNoEbo((GLcontext) r, mode, count, type, indices);    /* a group of rgltable.c's */
    else
        RglHook_GLDrawElements((GLcontext) r, mode, count, type, indices);
    if (own)
        Core_AutoDone(&r->core, &a);
}

/* few indices (a quad's 6): nothing to decide, straight on. TAB_VERTEX is
 * no reason to ask Rgltab_DrawElementsNoEbo: its walk is 225 instructions and
 * 61 cache lines. MEASURED in GLBench, which switches cube maps off before
 * each test (TAB_R, until V31_TexR looked, 2026-12-27): 6 indices 96 -> 85.5 us (0.76: 85), 24 with a lock
 * 202 -> 173, 96 365 -> 333.
 * 688 bytes in front of this object give every cache set of the locked way
 * room: 24 indices 173 -> 168 us, 48 226 -> 223, 96 333 -> 328. Not done, the
 * next change in here would undo it. */
void Hook_GLDrawElements(GLcontext context, GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    if ((ULONG) count < core_autoix_least && context != NULL
        && (((struct Rgl *) context)->tab_hooks & ~TAB_VERTEX) == 0)
        RglHook_GLDrawElements(context, mode, count, type, indices);
    else
        AutoDraw((struct Rgl *) context, mode, count, type, indices);
}

/* the table of a task with a context that has locked arrays itself, NULL: not
 * known, ask TaskLocks. Set at a context's first lock, forgotten at every
 * context's end. It saves AimElements the walk over the contexts, 25
 * instructions and FindTask, Forbid and Permit, at each switch of a vertex
 * program or fragment shader (2026-12-27) */
static MGLDispatchTable *locks_table = NULL;

/* a context of the calling task has locked arrays (split_min: rglsplit.c) */
static BOOL TaskLocks(void)
{
    struct Rgl *o;
    struct Task *me;
    BOOL yes;

    me = FindTask(NULL);
    yes = FALSE;
    Forbid();
    for (o = rgl_list; o != NULL; o = o->next)
        if (o->owner == me && o->split_min != 0)
            yes = TRUE;
    Permit();
    return yes;
}

/* a context's first glLockArraysEXT (rgltable.c Rgltab_SplitLock): the hook
 * out of the table */
ULONG V31_FirstLock(struct Core *c)
{
    struct Rgl *r, *o;
    MGLDispatchTable *t;
    BOOL groups;

    r = (struct Rgl *) c;
    r->split_min = Core_SplitMin(c);
    t = Shell_TaskTable();
    locks_table = t;
    if (t == NULL || t->GLDrawElements != Hook_GLDrawElements)
        return r->split_min;
    groups = FALSE;
    Forbid();
    for (o = rgl_list; o != NULL; o = o->next)
        if (o->tab_armed && o->tab_table == t && (o->tab_hooks & ~TAB_VERTEX) != 0)
            groups = TRUE;
    Permit();
    /* (another context's groups: the way that asks each context) */
    t->GLDrawElements = groups ? Rgltab_DrawElementsNoEbo : RglHook_GLDrawElements;
    if (r->tab_armed && r->tab_table == t && r->tab_hooks != 0)
        Rgltab_TableReset(r);           /* its own: the slot they ask for */
    return r->split_min;
}

/* ... and its end: back, for the task's next context */
static void AutoBack(void)
{
    MGLDispatchTable *t;

    locks_table = NULL;
    t = Shell_TaskTable();
    if (t != NULL && t->GLDrawElements == RglHook_GLDrawElements && !TaskLocks())
        t->GLDrawElements = Hook_GLDrawElements;
}

/* While blending is on (TAB_VB) the draws are the collector's -- after
 * whatever else the table chose for them */
static __attribute__((noinline)) void AimOurs(MGLDispatchTable *t, ULONG want)
{
    AimR(t, want);
    /* a vertex program replaces the TCL's blend: its own draws (TAB_VP) */
    if (!(want & TAB_VB) || (want & TAB_VB_VP))
    {
        /* off: the slots Aim does not set, back where they were */
        if (t->GLVertex2fv == Vb_GLVertex2fv)
            t->GLVertex2fv = MiniGLDispatchTable.GLVertex2fv;
        if (t->GLVertex4fv == Vb_GLVertex4fv)
            t->GLVertex4fv = MiniGLDispatchTable.GLVertex4fv;
        if (t->GLArrayElement == Vb_GLArrayElement)
            t->GLArrayElement = MiniGLDispatchTable.GLArrayElement;
        return;
    }
    t->GLBegin = Vb_GLBegin;
    t->GLEnd = Vb_GLEnd;
    t->GLVertex4f = Vb_GLVertex4f;
    t->GLVertex2fv = Vb_GLVertex2fv;
    t->GLVertex3fv = Vb_GLVertex3fv;
    t->GLVertex4fv = Vb_GLVertex4fv;
    t->GLArrayElement = Vb_GLArrayElement;
    t->GLDrawArrays = Vb_GLDrawArrays;
    t->GLMultiDrawArrays = Vb_GLMultiDrawArrays;
    t->GLDrawElements = Vb_GLDrawElements;
}

/* A table whose task has locked nothing: the hook in front of what the table
 * chose. An element buffer's draws (16: TAB_EBO) take a lock themselves. */
static __attribute__((noinline)) void AimElements(MGLDispatchTable *t, ULONG want)
{
    if (!(want & 16UL) && !TaskLocks())
        t->GLDrawElements = Hook_GLDrawElements;
    if (core31_tab_used)
        AimDraws(t, want);
}

/* rgltable.c's Aim, at its end, at each switch of a program or shader: two
 * compares where the program locks its arrays itself */
void V31_Aim(MGLDispatchTable *t, ULONG want)
{
    if (t != locks_table)
        AimElements(t, want);
    else if (core31_tab_used)
        AimDraws(t, want);              /* 2026-12-13: blending never on, no slot of ours */
}

/* --- point sprites and a vertex program's point size (sprite.c), 2026-12-26 --------- */

#ifdef RGL_SPRITE_PROBE
/* The card's first look (gmake RGL_DEFS=-DRGL_SPRITE_PROBE), never in the
 * shipped library: the low byte of SE_TCL_POINT_SPRITE_CNTL under a
 * program's point size (RadeonGLSpriteMult, decimal: 4 as ATI's driver, 10
 * as Mesa's), perspective left on for sprites (RadeonGLSpritePersp 1), no
 * wait around RE_CNTL (RadeonGLSpriteNoWait 1) */
static void SpriteProbe(void)
{
    static ULONG done = 0;

    if (done)
        return;
    done = 1;
    Sprite_ProbeMult = VbEnvNum("RadeonGLSpriteMult", 4) & 0xffUL;
    Sprite_ProbePersp = VbEnvNum("RadeonGLSpritePersp", 0);
    Sprite_ProbeNoWait = VbEnvNum("RadeonGLSpriteNoWait", 0);
}
#endif

/* sprite.c: a context starts to need its draws prepared. The table gets the
 * X31 group (one of the task's own; a task on the shared table draws its
 * sprites without it: right but for the perspective, sprite.c) */
static void SpriteTell(struct Core *c)
{
    struct CoreSprite *s;

    s = Core31_Sprite(c, 0);
    if (s != NULL)
        s->twice = SpriteTwice((struct Rgl *) c);
#ifdef RGL_SPRITE_PROBE
    SpriteProbe();
#endif
    Rgltab_Arm(c);
    if (core_state_hook != NULL)
        core_state_hook(c);             /* armed before: the group on, if it is not */
}

/* r2sEnable / r2sDisable of a cap rglprog.c does not know: ARB_vertex_program's
 * other one is glEnable's too, one state behind both. The answer: GL's error */
ULONG V31_ProgCap(struct Rgl *r, ULONG cap, ULONG on)
{
    if (cap != RGLP_VERTEX_PROGRAM_POINT_SIZE_ARB)
        return GL_INVALID_ENUM;
    MiniGLDispatchTable.MGLSetState((GLcontext) r, (GLenum) cap, (GLboolean) (on ? GL_TRUE : GL_FALSE));
    return 0;
}

/* autolock.c's switch, for measuring (2026-12-27): RadeonGLAutoLock = the
 * fewest vertices a glDrawArrays without a lock takes one of its own for,
 * 0 never (as up to 0.76), unset the library's own number. Read at the
 * first such draw after a context ended or the library was loaded. */
static ULONG AutoLockMin(ULONG def)
{
    return VbEnvNum("RadeonGLAutoLock", def);
}

/* ... and RadeonGLAutoElements = the microseconds glDrawElements' lock costs
 * before its first vertex (autolock.c), 0 never */
static ULONG AutoElementsCost(ULONG def)
{
    return VbEnvNum("RadeonGLAutoElements", def);
}

/* rglport.c's Port_Add, once at the library's start: rglprog.c's calls,
 * sprite.c told how to reach the table, core31.c how supersampling counts
 * pixels, autolock.c how to ask for its switch */
const struct RglProgIface *RglProg_Iface(void)
{
    sprite_tell = SpriteTell;
    core31_units = Ss_Window;
    core_auto_ask = AutoLockMin;
    core_autoix_ask = AutoElementsCost;
    return RglProg_IfaceBase();
}

/* --- MGLSetPointer's empty sprite (rgl.c) ------------------------------------------- */

/* One image for every context, and it is never freed: when the window has
 * just lost the activation, Intuition still writes the pointer's position
 * into it after ClearPointer, over what exec keeps in a free block (seen in
 * OMEGA TIDE, 2026-12-22; GLPtrLate on a native screen, 2026-12-23: 19 of
 * 30 times up to 17 frames later, and 6 of 6 after the library's expunge).
 * It hangs on a public semaphore nobody obtains, so the next load of the
 * library finds it again: 72 bytes of chip memory, once until the reboot.
 * NULL without chip memory: the pointer stays visible. Here, in the last
 * object, so nothing moves. */
struct BlankKeep
{
    struct SignalSemaphore sem;
    UWORD image[4];
    char name[18];
};

UWORD *Rgl_BlankImage(void)
{
    static const char name[18] = "RadeonGL.pointer";
    struct BlankKeep *k;
    int i;

    Forbid();
    k = (struct BlankKeep *) FindSemaphore((STRPTR) name);
    if (k == NULL)
    {
        k = (struct BlankKeep *) AllocMem(sizeof(*k), MEMF_CHIP | MEMF_PUBLIC | MEMF_CLEAR);
        if (k != NULL)
        {
            for (i = 0; i < 18; i++)
                k->name[i] = name[i];
            k->sem.ss_Link.ln_Name = k->name;
            AddSemaphore(&k->sem);
        }
    }
    Permit();
    return (k != NULL) ? k->image : NULL;
}

/* --- A line in the log at once (2026-12-24, cardmem.c) ----------------------------
 * As rgllog.c's Rgl_VramLine: for a program that may never get to the log
 * it writes at its end. s ends with a newline. */
void Rgl_LineNow(struct Core *c, const char *s)
{
    struct Rgl *r;
    struct FileHandle *h;
    LONG args[2];
    BPTR fh;

    r = (struct Rgl *) c;                   /* the core is its first field */
    fh = Open((STRPTR) r->log, MODE_READWRITE);
    if (fh == 0)
        return;
    h = BADDR(fh);
    if (h->fh_Type != NULL)                 /* (NIL:) */
    {
        (void) Seek(fh, 0, OFFSET_END);
        args[0] = (LONG) r->frame;
        args[1] = (LONG) s;
        (void) VFPrintf(fh, (STRPTR) "RadeonGL: frame %ld: %s", args);
    }
    (void) Close(fh);
}

/* tex13.c Tex13_Enable, after every glEnable and glDisable of a cube map or a
 * 3D texture, the masks as they are now. Until 2026-12-27 a glDisable with
 * none ever on set the slots for good, too: 0.6 us a glTexCoord2f for a
 * program that only makes sure cube maps are off */
void V31_TexR(struct Core *c)
{
    if (c->cube_on == 0 && c->vol_on == 0)
        return;
    TexRSlots(c);
}

/* what is linked behind keeps its place in the 68060's cache sets */
const unsigned char Rgl31_Pad[68] = { 0x52 };
