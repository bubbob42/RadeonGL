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
    struct V31Buf *next;        /* of the same hash (RglVbo.hash) */
    ULONG name;
    ULONG size;
    ULONG usage;
    UBYTE *data;                /* AllocVec'd, size bytes; NULL: no storage yet */
    ULONG mapped, access;
    ULONG bound_once;           /* a name from glGenBuffers is a buffer from its first bind */
    /* rglvbo.c's: */
    ULONG st;                   /* a draw may take its bytes as unchanged (Vbo_State) */
    ULONG gen;                  /* the generation of what it holds */
    ULONG drawn;                /* ... an address key was made of it */
    ULONG hot, when;            /* rewritten after a draw: how often in a row, the last frame */
    ULONG writes;               /* counts writes to it */
    struct VboRange *range;     /* range_size entries (a power of two), hashed; NULL: none yet */
    ULONG range_size, range_n;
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

struct RglVbo
{
    struct RglVbo *next;        /* every context with buffers */
    struct Rgl *r;
    struct V31Ctx *v;
    MGLDispatchTable *table;    /* the task table with the draws' slots; NULL: no buffer bound yet */
    struct V31Buf *hash[VBO_HASH];
    struct V31Buf *ab, *eb;     /* bound to GL_ARRAY_BUFFER, GL_ELEMENT_ARRAY_BUFFER */
    struct V31Buf *src[VBO_KINDS];  /* the buffer bound at each array's pointer call */
    /* the enabled arrays, looked at once until a pointer, a buffer or what
     * is enabled changes (Look) */
    ULONG ok;                   /* VBO_YES, VBO_NO, 0: not looked yet */
    ULONG on;                   /* what was enabled then */
    ULONG gen;                  /* the highest of their generations */
    ULONG n;
    ULONG step[VBO_ARRAYS], room[VBO_ARRAYS];   /* vertex i is in the buffer: i * step <= room */
    ULONG fits;                 /* vertices 0 .. fits - 1 are, in all of them (known so far) */
    ULONG key_gen, key;         /* c->static_gen for a generation */
    ULONG last;                 /* the last generation given */
    ULONG freed;                /* the highest of storage that has gone */
    ULONG freed_hot, freed_when;    /* ... its buffer's hot and when */
    ULONG split_min;            /* Core_SplitMin */
    /* glDrawRangeElements' range, while its draw is on the way */
    ULONG range, range_lo, range_hi;
    struct V31Buf up;           /* 0, 1, 2 ..: glDrawArrays' list, no program's buffer */
    struct VboBlock *block;     /* VBO_BLOCKS, from the first such draw on */
    /* what rgltable.c chose for the slots that are ours */
    void (*next_arrays)(GLcontext, GLenum, GLint, GLsizei);
    void (*next_multi)(GLcontext, GLenum, const GLint *, const GLsizei *, GLsizei);
};

#define VBO_YES 1UL
#define VBO_NO  2UL

struct RglVbo *Vbo_Make(struct Rgl *r, struct V31Ctx *v);   /* the first buffer's; NULL: no memory */
void Vbo_Free(struct RglVbo *x);            /* the context's end: its buffers, too */
void Vbo_FreeBuf(struct RglVbo *x, struct V31Buf *b);       /* (out of the hash already) */
void Vbo_Slots(struct RglVbo *x, MGLDispatchTable *t);      /* a buffer bound: the draws are ours */
void Vbo_Again(void);                       /* a context of the task's has gone, others may stay */
void Vbo_Written(struct RglVbo *x, struct V31Buf *b);       /* other bytes in its storage */
void Vbo_Storage(struct RglVbo *x, struct V31Buf *b);       /* it gets another one, or goes */
void Vbo_State(struct RglVbo *x, struct V31Buf *b);         /* usage, storage or mapping changed */
void Vbo_Aim(MGLDispatchTable *t);          /* rgltable.c has aimed t: our slots again */

#endif /* RADEONGL_RGLVBO_H */
