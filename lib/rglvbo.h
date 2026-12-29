/*
 * rglvbo.h -- vertex buffer objects: a context's buffers (rgl31.c, the
 * calls) and the draws from them (rglvbo.c, 2026-12-29).
 */

#ifndef RADEONGL_RGLVBO_H
#define RADEONGL_RGLVBO_H

#include "core.h"
#include "rglint.h"

struct V31Ctx;                  /* rgl31.c */

/* The index range of one draw of an element buffer, found once */
struct VboRange
{
    ULONG off, count, type;
    ULONG lo, hi;
    ULONG stamp;                /* its buffer's writes then: another number, an empty entry */
};

struct V31Buf
{
    /* rglvbo.c's, what each draw reads first: */
    ULONG st;                   /* a draw may take its bytes as unchanged (Vbo_State) */
    ULONG gen;                  /* the generation of what it holds */
    ULONG seen;                 /* the last draw that read vertices from it (RglVbo.serial); 0: none
                                 * since it was written */
    ULONG draws;                /* since then: how many, and how many of its first list */
    UBYTE *data;                /* AllocVec'd, size bytes; NULL: no storage yet */
    ULONG size;
    const struct VboRange *recent;  /* the last draw's list, 16 bits; else an empty one */
    ULONG first;                /* the first list drawn since it was written, or a later one (Listed) */
    ULONG others;               /* draws of others while it is hot */
    ULONG hot;                  /* written again and again: how often in a row (Vbo_Written) */
    ULONG writes;               /* counts writes to it */
    struct VboRange *range;     /* range_size entries (a power of two), hashed; NULL: none yet */
    ULONG range_size, range_n;
    /* rgl31.c's: */
    struct V31Buf *next;        /* of the same hash (RglVbo.hash) */
    ULONG name;
    ULONG usage;
    ULONG mapped, access;
    ULONG bound_once;           /* a name from glGenBuffers is a buffer from its first bind */
};

#define VBO_HASH    64          /* a power of two */
#define VBO_ARRAYS  5           /* the arrays a key is made of: position, colour, normal, two units */
#define VBO_KINDS   (3 + CORE_UNITS)    /* ... and the pointers remembered: every unit's */
#define VBO_BLOCKS  64          /* a power of two */

/* What the lists of indices that are read at each draw have used so far of
 * the arrays at a pointer: their vertices go to the card as one block */
struct VboBlock
{
    const void *at;             /* c->va.ptr */
    const void *list;
    ULONG lo, hi;
    ULONG debt;                 /* vertices sent and not yet drawn often enough */
};

/* Where an array's pointer points: its last pointer call */
struct VboFrom
{
    struct V31Buf *b;           /* the buffer bound then; NULL: into the program's memory */
    struct V31Buf *same;        /* that one bound again (NULL: none), the call need not go to rgl31.c's
                                 * record; VBO_ASK: it must */
    ULONG step, room;           /* vertex i is in the buffer: i * step < room; 0 without one */
    ULONG end;                  /* the room of a pointer to the buffer's start */
    UBYTE *base;                /* b->data */
};
#define VBO_ASK     ((struct V31Buf *) 1)

struct RglVbo
{
    /* what each draw reads first */
    struct V31Buf *ab, *eb;     /* bound to GL_ARRAY_BUFFER, GL_ELEMENT_ARRAY_BUFFER */
    ULONG serial;               /* the draw: another number each, never 0 */
    ULONG split_min;            /* Core_SplitMin */
    struct VboFrom from[VBO_KINDS];
    struct RglVbo *next;        /* every context with buffers */
    struct Rgl *r;
    struct V31Ctx *v;
    MGLDispatchTable *table;    /* the task table with the draws' slots; NULL: no buffer bound yet */
    struct V31Buf *hash[VBO_HASH];
    /* the arrays of the draw on its way (Static) */
    ULONG on;                   /* those it reads, all in static buffers */
    ULONG gen;                  /* the highest of their generations */
    ULONG last;                 /* the last generation given */
    ULONG freed;                /* the highest of storage that has gone */
    ULONG freed_hot, freed_n;   /* buffers that went while they were hot: how hot, how many */
    /* glDrawRangeElements' range, while its draw is on the way */
    ULONG range, range_lo, range_hi;
    struct V31Buf up;           /* 0, 1, 2 ..: glDrawArrays' list, no program's buffer */
    struct VboBlock *block;     /* VBO_BLOCKS, from the first such draw on */
    /* what rgltable.c chose for the slots that are ours */
    void (*next_arrays)(GLcontext, GLenum, GLint, GLsizei);
    void (*next_multi)(GLcontext, GLenum, const GLint *, const GLsizei *, GLsizei);
};

struct RglVbo *Vbo_Make(struct Rgl *r, struct V31Ctx *v);   /* the first buffer's; NULL: no memory */
void Vbo_Free(struct RglVbo *x);            /* the context's end: its buffers, too */
void Vbo_FreeBuf(struct RglVbo *x, struct V31Buf *b);       /* (out of the hash already) */
void Vbo_From(struct RglVbo *x, ULONG k, struct V31Buf *b, ULONG set);  /* array k's pointer has come from b */
void Vbo_Slots(struct RglVbo *x, MGLDispatchTable *t);      /* a buffer bound: the draws are ours */
void Vbo_Again(void);                       /* a context of the task's has gone, others may stay */
void Vbo_Written(struct RglVbo *x, struct V31Buf *b);       /* other bytes in its storage */
void Vbo_Storage(struct RglVbo *x, struct V31Buf *b);       /* it gets another one, or goes */
void Vbo_State(struct RglVbo *x, struct V31Buf *b);         /* usage, storage or mapping changed */
void Vbo_Aim(MGLDispatchTable *t);          /* rgltable.c has aimed t: our slots again */
/* the pointer slots from the first buffer bound on */
void Vbo_GLVertexPointer(GLcontext context, GLint size, GLenum type, GLsizei stride, const GLvoid *p);
void Vbo_GLColorPointer(GLcontext context, GLint size, GLenum type, GLsizei stride, const GLvoid *p);
void Vbo_GLTexCoordPointer(GLcontext context, GLint size, GLenum type, GLsizei stride, const GLvoid *p);
void Vbo_GLNormalPointer(GLcontext context, GLenum type, GLsizei stride, const GLvoid *p);
/* rgl31.c: array k's, with its record */
void V31_Pointer(struct Rgl *r, ULONG k, GLint size, GLenum type, GLsizei stride, const GLvoid *p);

#endif /* RADEONGL_RGLVBO_H */
