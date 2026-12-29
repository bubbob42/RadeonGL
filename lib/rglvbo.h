/*
 * rglvbo.h -- vertex buffer objects: a context's buffers (rgl31.c, the
 * calls) and the draws from them (rglvbo.c, 2026-12-29).
 */

#ifndef RADEONGL_RGLVBO_H
#define RADEONGL_RGLVBO_H

#include "core.h"
#include "rglint.h"

struct V31Ctx;                  /* rgl31.c */

/* A mesh drawn in parts: the vertices that its lists use, one block on the card */
struct VboGroup
{
    const void *at;             /* c->va.ptr; NULL: free */
    ULONG window;               /* the lists' first vertices: this one's times VBO_WINDOW on */
    ULONG lo, hi;
    ULONG id;                   /* the range as one number (GROUP_ID); 0: none yet */
    ULONG debt;                 /* vertices sent and not yet drawn often enough */
    ULONG used;                 /* RglVbo.serial then */
    ULONG alone;                /* how often in a row a list came, and no part behind it */
    ULONG learn;                /* a list came that the range did not have: look at all of them */
    ULONG sent;                 /* its vertices were on the card once */
    ULONG loose;                /* its parts differ in more than their lists: no block for so many frames */
    ULONG torn;                 /* ... from this one on (Core.epoch) */
    ULONG often;                /* how often in a row its debt was too much */
};

/* The index range of one draw of an element buffer, found once (64 bytes) */
struct VboRange
{
    ULONG off, count, type;
    ULONG lo, hi;
    ULONG stamp;                /* its buffer's writes then: another number, an empty entry */
    /* drawn as a part of a mesh (rglvbo.c Part): */
    ULONG hold;                 /* the range it was packed for (VboGroup.id); 0: none */
    ULONG mode;
    struct VboRange *next;      /* the part drawn behind it the last time */
    struct VboGroup *group;
    ULONG slot, h1, h2;         /* its block on the card: core.uslot, the entry's key */
    ULONG whole, prim;          /* the indices that mode draws, its bits for the card */
    const void *at;             /* c->va.ptr when it was read */
};

/* The arrays as they are set, all that are on in static buffers (rglvbo.c Set) */
struct VboSet
{
    ULONG on;                   /* which: 1 position, 2 colour, 4 normal, 8, 16 the units'; 0: free */
    ULONG number;               /* of its own; 0: no VboDraw has it yet */
    ULONG changes;              /* RglVbo.changes when it was last looked at whole */
    ULONG gen;                  /* the highest of the buffers' generations */
    struct CoreArray a[5];
    struct V31Buf *buf[5];      /* the buffers, each once; NULL behind the last */
    ULONG twice;                /* it was drawn from more than once */
    ULONG used;                 /* RglVbo.set_used then */
};

/* A draw as it went the last time (rglvbo.c Part): what it was made of, and where
 * its vertices and its list lie on the card */
struct VboDraw
{
    const void *list;           /* V31Buf.data and the offset; NULL: free */
    ULONG count;
    ULONG kind;                 /* the units, a normal (<< 8), the mode (<< 16), VboDraw.st read (<< 24) */
    ULONG color;                /* the current one, while no array has any; else 0 */
    ULONG set;                  /* VboSet.number */
    ULONG gen;                  /* the list's buffer's */
    ULONG vslot, v1, v2;        /* the vertices: core.uslot, the entry's key */
    ULONG lslot, l1, l2;        /* the list */
    ULONG epoch;                /* Core.epoch when it was last drawn */
    ULONG n;                    /* vertices */
    ULONG whole, prim;          /* as in VboRange */
    ULONG vd;                   /* dwords a vertex */
    ULONG most;                 /* RglVbo.hold_most */
    ULONG st[2][2];             /* the current coordinates of units without an array */
    struct VboGroup *group;     /* the vertices are its block (its id then: hold); NULL: the list's own */
    ULONG hold;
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
    struct VboRange *recent;    /* the last draw's list, 16 bits, not a part; else an empty one */
    ULONG first;                /* the first list drawn since it was written, or a later one (Listed) */
    ULONG others;               /* draws of others while it is hot */
    ULONG hot;                  /* written again and again: how often in a row (Vbo_Written) */
    ULONG writes;               /* counts writes to it */
    struct VboRange *range;     /* range_size entries (a power of two), hashed; NULL: none yet */
    ULONG range_size, range_n;
    struct VboRange **link;     /* where the part that comes next is noted: in the last one, or here: */
    struct VboRange *part;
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
#define VBO_GROUPS  64          /* a power of two */
#define VBO_SET_BITS    8       /* the numbers of both, four places for each */
#define VBO_DRAW_BITS   9
#define VBO_SETS    (1UL << VBO_SET_BITS)
#define VBO_DRAWS   (1UL << VBO_DRAW_BITS)

/* core.lk_valid behind a part's draw: the vertices RglVbo.hold_lo .. hold_hi of the
 * arrays, as they are set, lie at lk_gpu. The core sets 1 behind an upload and
 * 0 for whatever ends a lock's (array.c), and asks for 0 alone */
#define VBO_HELD    2UL
/* ... behind a draw that went as it did before (VboDraw), with VBO_HELD or without: the
 * arrays are those of RglVbo.set still */
#define VBO_SAME    4UL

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
    /* the mesh drawn in parts, while core.lk_valid is VBO_HELD */
    ULONG hold;                 /* VboGroup.id */
    ULONG hold_n;               /* vertices */
    ULONG hold_vd;              /* dwords of each */
    ULONG hold_draws, hold_pays;    /* Part's, not yet in the buffers' and the group's counts */
    ULONG hold_lo, hold_hi, hold_gen;
    struct VboGroup *hold_group;
    struct V31Buf *const *hold_buf; /* the arrays', each once; NULL behind the last: a VboSet's, or */
    struct V31Buf *hold_bufs[VBO_ARRAYS];
    ULONG hold_set;             /* that VboSet.number; 0: hold_bufs */
    struct VboGroup *group;     /* VBO_GROUPS, from the first such mesh on */
    /* the draws that go as before */
    struct VboDraw *draw;       /* VBO_DRAWS, from the first one that sent nothing on */
    struct VboSet *sets;        /* VBO_SETS */
    struct VboSet *set;         /* the last draw's arrays */
    ULONG set_draws;            /* draws from them, not yet in the buffers' counts */
    ULONG set_last;             /* the last VboSet.number given */
    ULONG set_used;             /* counts the changes from one set to another */
    ULONG checked;              /* set is the draw's on its way: from Part to Alone */
    ULONG many;                 /* the draw before this one was a part behind another (lk_valid then) */
    ULONG changes;              /* counts Vbo_State's calls */
    ULONG no_draws;             /* no memory for them */
    /* where a mesh in parts changes too much between them */
    ULONG apart;                /* so many of the next parts go on their own */
    ULONG poor;                 /* how often in a row it was no use: 0 .. 5 */
    ULONG narrow;               /* how often the stream had no room for the block */
    ULONG hold_most;            /* so many indices at most: with more in a lock the core draws vertex by vertex */
    struct RglVbo *next;        /* every context with buffers */
    struct Rgl *r;
    struct V31Ctx *v;
    MGLDispatchTable *table;    /* the task table with the draws' slots; NULL: no buffer bound yet */
    struct Task *task;          /* ... its task */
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
