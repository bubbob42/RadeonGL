/*
 * rglvbo.c -- the draws from vertex buffer objects (2026-12-29); the calls
 * that make and fill them are rgl31.c's.
 *
 * GL_STATIC_DRAW says what RadeonGL's own hints GL_RGL_STATIC_ARRAYS_HINT and
 * GL_RGL_STATIC_INDICES_HINT say, and says it for every library: these bytes
 * stay. The upload cache (src/core/array.c) then keys a draw by addresses and
 * reads neither the vertices nor the list. MEASURED on the A4000D (GLBench,
 * 0.77), million triangles a second in one draw of 29250 indices, with a
 * lock, with the hints, from static buffers: coloured 0.40, 21.1, 0.61;
 * lit 0.21, 8.2, 0.24. So here a draw whose arrays (those it reads) come from
 * such buffers goes under the hints, for this one draw, and the program's own
 * are back behind it.
 *
 * THE GENERATION. An address alone is no key: glBufferData writes new bytes to
 * it, or the storage goes and another buffer gets the memory. Each buffer
 * has a generation, from one counter that never gives a number twice, and
 * takes the next when its bytes change or go after a draw has read them.
 * New storage starts at the highest that has gone. A draw's keys carry the
 * HIGHEST generation of the buffers it reads: if the bytes at one address
 * differ between two draws, the buffer there took its number after the first
 * one, so the second one's highest is above the first one's. (Not a mix
 * of them all: two mixes can be equal by chance, and equal keys draw the wrong
 * mesh.) One buffer rewritten leaves the blocks of the others alone, and the
 * meshes that never change share the generation 0: several index lists use
 * one block of vertices.
 *
 * WRITTEN AGAIN AND AGAIN. New bytes are a new generation, and with it goes to
 * the card what did not change: the lists of a vertex buffer, the vertices of
 * an element buffer. That is worth it when the same bytes are drawn often
 * enough (VBO_WORTH) before the next ones come. After VBO_HOT contents in a row
 * that were not, the buffer is treated as GL_DYNAMIC_DRAW, as up to 0.77 -- and
 * as soon as one is, static again, at once. Only draws count, no frames: a
 * program may refill a buffer once a frame and draw it a hundred times, or draw
 * for seconds without a frame's end (GLBench; into a framebuffer object).
 * A buffer that goes while it is hot leaves that to the next new one: deleted
 * and made anew for each draw is the same.
 *
 * LISTS THAT ARE READ. The arrays static, the list in the program's memory or
 * in a buffer that is not: the vertices still stay on the card, the list goes
 * by its bytes. The key of the vertices has their range in it, and such a
 * list is often another one in each frame: Block keeps a range that covers
 * what this list has used so far. If it has to be sent again and again (the
 * cache is full, the program writes) its debt grows, and the draw
 * goes the old way until the indices drawn that way have paid for it.
 *
 * DRAWN IN PARTS. A mesh is often drawn in parts: the pointers once, then many
 * lists with other matrices, textures, program parameters between. A lock of the
 * program's around them sends or finds the vertices once; a range, a key and a
 * lookup for each part was up to twice the work (GLBench's Aquarium, 150 us a
 * draw more, Hamiller). So the vertices stay valid behind such a draw, as
 * in a lock (VBO_HELD), and Part draws the next one from them with the core's
 * own packets. They are those that all the lists of the mesh use (Group), one
 * block: known when each of them has been drawn once, on its own. Where a list
 * lies on the card its VboRange knows. What ends it: every
 * call that sets a pointer, an array on or off or a lock, a vertex block of any
 * other draw's, a wait for the card and all that comes with one (a frame's end,
 * the stream from its start, a texture written, the cache cleared, resized or
 * gone, the heap moved) -- there the core clears lk_valid itself -- and a buffer
 * written, mapped or gone (Vbo_State). What is asked at each draw: the units,
 * the normal and the current values the vertices were packed with, as the core
 * does in a lock.
 *
 * A MESH WHOSE PARTS DIFFER in more than their lists (a colour each, lit and not
 * lit in turn, a unit on and off: GLBench's Car Showroom) gains nothing from one
 * block: it would go to the card once for each value. Such a mesh is torn (Hold),
 * and gets no block in the next frames (VboGroup.loose: 4, twice as many when it
 * is torn again soon after, VBO_LOOSE at most). Each part is a draw on its
 * own, as if there were no parts. Nor does a block help that does not stay on the
 * card: array.c has no key for some layouts. Where it has to be sent again
 * for a few parts in each frame, as the landscape of GLBench's Valley, it is tried
 * less and less often (VboGroup.often).
 *
 * THE SAME DRAW AGAIN. What such a part costs is its two keys and lookups. So a draw
 * that sent nothing is noted (Note): its list, count and mode, the units, the
 * colour and the values of no array, the arrays (a VboSet, a number for all five
 * pointers and their buffers' generations), and where its two blocks lie in the
 * cache. When it comes again, Part finds it by these and draws it from there, if
 * the blocks are still those (their keys are compared). Each of them is compared,
 * none is only hashed: a colour that differs is never drawn from vertices with
 * another one in them. Asked only behind a draw with the same pointers: where
 * they are set for each one, the table would cost more than it saves. And a
 * program's lights go on and off between parts: Vbo_Sync gives the task's table
 * back what rgltable.c would, without making it anew.
 *
 * glDrawArrays is the list 0, 1, 2 .. from arrays that start at first: one list
 * on the card for all of them.
 *
 * All else goes as up to 0.77: what is mapped, too big for the lock's way,
 * units above 1 (no upload cache there), 32 and 8 bit lists (their vertices
 * go with each draw; also under the hints).
 *
 * The draws get here through the task's table, from the first glBindBuffer on
 * (Vbo_Slots); rgltable.c aims it, Vbo_Aim comes behind it. A program without
 * buffers has none of this in its table. Linked last (Makefile RGL31_LAST).
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <libraries/minigl_dispatch.h>

#include "rgl_dispatch.h"
#include "rgl.h"
#include "rglint.h"
#include "rgltable.h"
#include "rglvbo.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "r200reg.h"
#define ARRAYFETCH_ATTRIBS
#include "arrayfetch.h"

extern const MGLDispatchTable MiniGLDispatchTable;     /* rgl_dispatch.c */

/* rgltable.c's groups that a draw of arrays must ask for its way: PM, VP,
 * SPLIT, X31, VB and the one a list being made leaves (not LIT and the texture
 * coordinates' slots, and not EBO: that is this file) */
#define GROUPS      (2UL | 4UL | 8UL | 32UL | 64UL | 0x80000000UL)

/* of these the ones a draw in a lock needs not ask the table about (InLock) */
#define GROUP_VP    4UL
#define GROUP_SPLIT 8UL

/* ... LIT, and all a table holds whose context draws from buffers and has
 * nothing else on (Vbo_Sync) */
#define GROUP_LIT   1UL
#define GROUP_EBO   16UL

#define VBO_HOT     3UL
/* Draws of the same bytes that are worth a key. A buffer that turns static in
 * between costs, at worst, one more sending of what it draws. MEASURED on the
 * A4000D (GLBench, a draw of 29250 indices and 5929 vertices): the list read 8 ms,
 * the vertices read for their key 2, sent 8 (coloured) to 32 (lit). A hot vertex
 * buffer pays list and vertices with each draw, so one draw is worth the
 * sending; a hot list pays 8 with each and would send all its vertices, worth
 * one to four draws, eight where a vertex has 2.5 indices and not 5. Behind eight
 * it is no more than they have cost, whatever comes after them */
#define VBO_WORTH   8UL
#define VBO_OTHERS  64UL        /* a power of two (Listed) */
#define VBO_END     0x7ffffff0UL    /* the counter's last number: nothing is static any more */
#define VBO_LEAST   12              /* vertices or indices worth a lock (autolock.c AUTOLOCK_MIN) */
#define VBO_SCAN    8UL             /* a list this short: read, not looked up */
#define VBO_RANGES  2048UL          /* a buffer's table of ranges at most */
#define VBO_GROWN   8192UL          /* a block of Block's grows no further */
#define VBO_VD      11UL            /* dwords a vertex at most: position, normal, colour, two units */
#define VBO_WINDOW  13              /* a group's lists start in the same 8192 vertices */
#define VBO_WIDEST  12288UL         /* ... and use no more than this many */
#define VBO_PAYS    32UL            /* a part's draw saves the time of sending this many vertices */
#define VBO_ALONE   8UL             /* no parts behind the first list so often: not drawn in parts */
#define VBO_OFTEN   6UL             /* a block that has to be sent again: tried 64 times less often at last */
#define VBO_LOOSE   64UL            /* parts that differ: no block for so many frames at most */
#define VBO_KEPT    3UL             /* a noted draw keeps its place so long (Core.epoch) */
#define VBO_NARROW  16UL            /* the stream has no room so often: the card is waited for */
#define VBO_ALIGN   64UL            /* bytes a block and a list take more in the stream at most (array.c DrawLocked) */

/* (in the hook they save their registers before the first compare) */
#ifdef __GNUC__
#define VBO_COLD __attribute__((noinline))
#else
#define VBO_COLD
#endif

static struct RglVbo *vbo_list = NULL;

/* --- the buffers' generations -------------------------------------------------------- */

/* No list: V31Buf.recent, .part, VboRange.next (never written to) */
static struct VboRange no_range = { 0, 0, 0, 0, 0, 0, 0, 0, NULL, NULL, 0, 0, 0, 0, 0, NULL };

/* b's table is another one, or empty */
static void Unlisted(struct V31Buf *b)
{
    b->recent = &no_range;
    b->part = &no_range;
    b->link = &b->part;
}

/* The draws from the arrays of x->set into the counts of their buffers */
static void Counted(struct RglVbo *x)
{
    ULONG k;

    for (k = 0; k < VBO_ARRAYS && x->set->buf[k] != NULL; k++)
        x->set->buf[k]->draws += x->set_draws;
    x->set_draws = 0;
}

/* The parts drawn since the last time into the counts of their buffers and
 * of their group */
static void Settle(struct RglVbo *x)
{
    struct VboGroup *g;
    ULONG k;

    if (x->set_draws != 0)
        Counted(x);
    if (x->hold_draws == 0)
        return;
    for (k = 0; k < VBO_ARRAYS && x->hold_buf[k] != NULL; k++)
        x->hold_buf[k]->draws += x->hold_draws;
    g = x->hold_group;
    g->debt -= (g->debt < x->hold_pays) ? g->debt : x->hold_pays;
    g->alone = 0;
    if (x->hold_draws > 1)
        x->poor = 0;
    x->hold_draws = 0;
    x->hold_pays = 0;
}

void Vbo_State(struct RglVbo *x, struct V31Buf *b)
{
    x->r->core.lk_valid = 0;        /* no part is drawn from what was there */
    x->changes++;                   /* (VboSet) */
    b->st = (b->usage == GL_STATIC_DRAW && b->data != NULL && !b->mapped && b->hot < VBO_HOT
             && x->last < VBO_END) ? 1UL : 0UL;
    if (b->recent == NULL)
        Unlisted(b);
}

void Vbo_Written(struct RglVbo *x, struct V31Buf *b)
{
    Settle(x);
    b->writes++;                    /* its ranges */
    b->range_n = 0;
    Unlisted(b);
    if ((b->seen | b->first) != 0)
    {
        /* what it held was drawn: often enough? */
        if (x->last < VBO_END)
            x->last++;
        b->gen = x->last;
        b->hot = (b->draws >= VBO_WORTH) ? 0 : b->hot + 1;
        b->seen = 0;
        b->first = 0;
        b->draws = 0;
        b->others = 0;
    }
    Vbo_State(x, b);
}

/* b's storage is about to go, or to come: call it before the old one is
 * freed and before the new one is drawn */
void Vbo_Storage(struct RglVbo *x, struct V31Buf *b)
{
    Vbo_Written(x, b);
    if (b->gen > x->freed)
        x->freed = b->gen;
    b->gen = x->freed;
    if (b->data == NULL && b != &x->up && x->freed_n != 0)
    {
        /* a new one in the place of a hot one that has gone (Vbo_FreeBuf) */
        x->freed_n--;
        if (b->hot < x->freed_hot)
            b->hot = x->freed_hot;
    }
}

/* b is hot, and what it holds has been drawn once more: static again? */
static void Cool(struct RglVbo *x, struct V31Buf *b)
{
    if (b->hot >= VBO_HOT && b->draws >= VBO_WORTH)
    {
        b->hot = 0;
        Vbo_State(x, b);
    }
}

/* A draw from element buffer b. New bytes in it would send all the vertices it
 * draws again, so many draws say little: a level may have a hundred parts in
 * one buffer and draw each once. How often does the first one come again? One
 * that does not (out of sight, or the program draws more parts than this many)
 * gives way to a later one, after 64 others, 128, 256 .. */
static void Listed(struct RglVbo *x, struct V31Buf *b, ULONG key)
{
    if (b->usage != GL_STATIC_DRAW)
        return;
    if (b->first == 0)
        b->first = key;
    if (b->first == key)
        b->draws++;
    else if (!b->st)
    {
        b->others++;
        if (b->others >= VBO_OTHERS && (b->others & (b->others - 1)) == 0)
            b->first = key;
    }
    if (!b->st)
        Cool(x, b);
}

/* ... its key: where its list and its vertices are (even, never 0) */
#define LISTED(c, off)  ((off) + (ULONG) (c)->va.ptr)

/* c->static_gen for a generation. Its top bit is never set in the program's
 * own (a count of glHint, of lists and buffer writes). The factor (odd: no two
 * give the same) keeps generations next to each other far apart, as array.c
 * puts the first vertex into the same word with an exclusive or */
#define KEY(gen)    ((((gen) * 0x1e3779b1UL) & 0x7fffffffUL) | 0x80000000UL)

/* --- the arrays ------------------------------------------------------------------------ */

static const struct CoreArray *Arr(const struct Core *c, ULONG k)
{
    return (k == 0) ? &c->va : (k == 1) ? &c->ca : (k == 2) ? &c->na : &c->ta[k - 3];
}

/* Array k's pointer has come from b (NULL: into the program's memory), the
 * core's record is made; set: by a pointer call of its own that took effect,
 * not by glInterleavedArrays */
void Vbo_From(struct RglVbo *x, ULONG k, struct V31Buf *b, ULONG set)
{
    const struct CoreArray *a;
    struct VboFrom *f;
    ULONG size, at;

    f = &x->from[k];
    f->b = b;
    f->same = set ? b : VBO_ASK;
    f->step = 1;
    f->room = 0;
    f->end = 0;
    f->base = NULL;
    if (b == NULL || b->data == NULL)
        return;
    a = Arr(&x->r->core, k);
    f->base = b->data;
    size = a->size * TypeSize(a->type);
    f->step = (a->stride != 0) ? a->stride : size;
    if (f->step <= 0xffffUL && size <= b->size)
    {
        f->end = b->size - size + 1;
        /* (the pointer is asked, not the call: one that failed has left the
         * old one) */
        at = (ULONG) a->ptr - (ULONG) b->data;
        if (at < f->end)
            f->room = f->end - at;
    }
}

/* array k, if it is on: counted, and in a static buffer or not */
#define LOOK(a, k) \
    if ((a).enabled) \
    { \
        f = &x->from[k]; \
        b = f->b; \
        if (b == NULL || b->usage != GL_STATIC_DRAW) \
            others |= 1UL << (k); \
        else \
        { \
            if (b->seen != serial) \
            { \
                b->seen = serial; \
                b->draws++; \
            } \
            if (!b->st) \
                Cool(x, b); \
            if (!b->st || f->room == 0) \
                others |= 1UL << (k); \
            else \
            { \
                on |= 1UL << (k); \
                if (b->gen > gen) \
                    gen = b->gen; \
            } \
        } \
    }

/* Every array the draw reads in a static buffer? (For each draw: it counts
 * them, too) */
static ULONG Static(struct RglVbo *x, struct Core *c)
{
    const struct VboFrom *f;
    struct V31Buf *b;
    ULONG gen, on, others, serial;

    if (!c->va.enabled || x->from[0].b == NULL)
        return 0;
    serial = x->serial += 2;
    gen = 0;
    on = 0;
    others = 0;
    LOOK(c->va, 0)
    LOOK(c->ca, 1)
    LOOK(c->na, 2)
    LOOK(c->ta[0], 3)
    LOOK(c->ta[1], 4)
    /* a normal or a coordinate that is on and not read does not matter */
    if (others != 0
        && ((others & 3) != 0 || ((others & 4) != 0 && c->vnorm) || ((others >> 3) & Core_UnitsOn(c) & 3) != 0))
        return 0;
    x->on = on;
    x->gen = gen;
    return 1;
}

/* vertices 0 .. last lie in the buffers (after Static) */
static ULONG Fits(const struct RglVbo *x, ULONG last)
{
    const struct VboFrom *f;
    ULONG on;

    for (on = x->on, f = x->from; on != 0; on >>= 1, f++)
        if ((on & 1) != 0
            && ((last <= 0xffffUL) ? last * f->step >= f->room : (f->room - 1) / f->step < last))
            return 0;
    return 1;
}

/* glDrawRangeElements' range, if it is worth taking: no more vertices than
 * the list may use, all in the buffers (a wider one says little, and
 * some programs give the whole mesh's) */
static ULONG Given(struct RglVbo *x, GLsizei count, ULONG *lo, ULONG *hi)
{
    if (!x->range || x->range_hi - x->range_lo >= (ULONG) count || !Fits(x, x->range_hi))
        return 0;
    *lo = x->range_lo;
    *hi = x->range_hi;
    return 1;
}

/* --- the lists ------------------------------------------------------------------------- */

#define SEE(k)  v = p16[k]; if (v > h) h = v; else if (v < l) l = v;

/* the smallest and the largest index */
static void Scan(const void *list, ULONG type, ULONG n, ULONG *lo, ULONG *hi)
{
    const UBYTE *p8;
    const UWORD *p16;
    const ULONG *p32;
    UWORD v, l, h;
    ULONG x, small, large;

    if (type == GL_UNSIGNED_SHORT)
    {
        p16 = (const UWORD *) list;
        l = h = p16[0];
        for (; n >= 8; n -= 8, p16 += 8)
        {
            SEE(0) SEE(1) SEE(2) SEE(3) SEE(4) SEE(5) SEE(6) SEE(7)
        }
        for (; n != 0; n--, p16++)
        {
            SEE(0)
        }
        *lo = l;
        *hi = h;
        return;
    }
    p8 = (const UBYTE *) list;
    p32 = (const ULONG *) list;
    small = 0xffffffffUL;
    large = 0;
    for (; n != 0; n--)
    {
        x = (type == GL_UNSIGNED_BYTE) ? *p8++ : *p32++;
        if (x < small)
            small = x;
        if (x > large)
            large = x;
    }
    *lo = small;
    *hi = large;
}

/* the draw's entry in the buffer's table, or the empty one it belongs into */
static struct VboRange *Entry(const struct V31Buf *b, ULONG off, ULONG count, ULONG type)
{
    struct VboRange *e;
    ULONG i;

    i = (off >> 2) ^ (off >> 10) ^ (count * 5);
    for (;; i++)
    {
        e = &b->range[i & (b->range_size - 1)];
        if (e->stamp != b->writes || (e->off == off && e->count == count && e->type == type))
            return e;
    }
}

/* Room for one more range (at most half of the table is in use, so Entry
 * ends); 0: no memory */
static ULONG Grow(struct V31Buf *b)
{
    struct VboRange *old;
    struct VboRange *t;
    struct VboRange *e;
    ULONG size, i, was;

    if (b->range_n * 2 < b->range_size)
        return 1;
    Unlisted(b);
    was = b->range_size;
    size = (was != 0) ? was * 4 : 8;
    t = (size <= VBO_RANGES) ? (struct VboRange *) AllocVec(size * sizeof(*t), MEMF_ANY | MEMF_CLEAR) : NULL;
    if (t == NULL)
    {
        /* full: from the start again */
        for (i = 0; i < was; i++)
            b->range[i].stamp = 0;
        b->range_n = 0;
        return (was != 0) ? 1UL : 0UL;
    }
    old = b->range;
    b->range = t;
    b->range_size = size;
    for (i = 0; i < was; i++)
        if (old[i].stamp == b->writes)
        {
            e = Entry(b, old[i].off, old[i].count, old[i].type);
            *e = old[i];
            e->next = &no_range;
        }
    if (old != NULL)
        FreeVec(old);
    return 1;
}

/* A list that is not in the table: read, and put there. NULL: no memory (lo and
 * hi are right) */
static struct VboRange *Known(const struct Core *c, struct V31Buf *b, ULONG off, ULONG count, ULONG type,
                              ULONG *lo, ULONG *hi)
{
    struct VboRange *e;

    Scan(b->data + off, type, count, lo, hi);
    if (!Grow(b))
        return NULL;
    e = Entry(b, off, count, type);
    *e = no_range;
    e->off = off;
    e->count = count;
    e->type = type;
    e->lo = *lo;
    e->hi = *hi;
    e->stamp = b->writes;
    e->next = &no_range;
    e->at = (const void *) c->va.ptr;
    b->range_n++;
    return e;
}

/* the range of an element buffer's draw: read once while the buffer stays */
static void Range(const struct Core *c, struct V31Buf *b, ULONG off, ULONG count, ULONG type, ULONG *lo, ULONG *hi)
{
    struct VboRange *e;

    if (count <= VBO_SCAN)
    {
        Scan(b->data + off, type, count, lo, hi);
        return;
    }
    e = (b->range != NULL) ? Entry(b, off, count, type) : NULL;
    if (e != NULL && e->stamp == b->writes)
    {
        *lo = e->lo;
        *hi = e->hi;
    }
    else
        e = Known(c, b, off, count, type, lo, hi);
    if (e != NULL && type == GL_UNSIGNED_SHORT && e->group == NULL)
        b->recent = e;
}

/* --- the draws ------------------------------------------------------------------------- */

static void Err(struct Rgl *r, ULONG e, const char *where)
{
    Core_Error(&r->core, e);
    if (r->err_where == NULL)
    {
        r->err_where = where;
        r->err_arg = e;
    }
}

/* the core has said an error in a draw of elements: the first one's words */
static void Noted(struct Rgl *r, GLenum type)
{
    if (r->err_where == NULL)
    {
        r->err_where = "glDrawElements";
        r->err_arg = type;
    }
}

static void InLock(struct Rgl *r, GLenum mode, GLsizei count, GLenum type, const GLvoid *list);

/* a draw of elements as the table would have it without a buffer */
static void Go(struct Rgl *r, GLenum mode, GLsizei count, GLenum type, const GLvoid *list)
{
    if ((r->tab_hooks & GROUPS) == 0)
        RglHook_GLDrawElements((GLcontext) r, mode, count, type, list);
    else if (r->core.lock_count != 0 && (r->tab_hooks & (GROUPS & ~(GROUP_VP | GROUP_SPLIT))) == 0)
        InLock(r, mode, count, type, list);
    else
        Rgltab_DrawElementsNoEbo((GLcontext) r, mode, count, type, list);
}

/* ... and from the program's memory: with autolock.c's lock while the context
 * has locked nothing itself (rgl31.c AutoDraw, which counts an element
 * buffer among the reasons to ask the table) */
static VBO_COLD void Plain(GLcontext context, GLenum mode, GLsizei count, GLenum type, const GLvoid *list)
{
    struct Rgl *r;
    struct CoreAuto a;
    ULONG own;

    r = (struct Rgl *) context;
    own = 0;
    if (r->split_min == 0 && (ULONG) count >= core_autoix_least)
        own = Core_AutoElements(&r->core, &a, mode, (LONG) count, type, list);
    Go(r, mode, count, type, list);
    if (own)
        Core_AutoDone(&r->core, &a);
}

/* The program's hints while a draw has ours */
struct Hold
{
    ULONG arrays, indices, gen, tag, dynamic;
};

static void Take(struct Core *c, struct Hold *h, ULONG key, ULONG indices)
{
    h->arrays = c->static_arrays;
    h->indices = c->static_indices;
    h->gen = c->static_gen;
    h->tag = c->static_tag;
    h->dynamic = c->dynamic_arrays;
    c->static_arrays = 1;
    c->static_indices = indices;
    c->static_gen = key;
    c->static_tag = 0;
    c->dynamic_arrays = 0;
}

static void Back(struct Core *c, const struct Hold *h)
{
    c->static_arrays = h->arrays;
    c->static_indices = h->indices;
    c->static_gen = h->gen;
    c->static_tag = h->tag;
    c->dynamic_arrays = h->dynamic;
}

/* n vertices and a list of count fit the stream in any layout, so no
 * draw needs to go in pieces: the lock is two words. Else it is the
 * table's glLockArraysEXT (rglsplit.c) */
static ULONG Whole(const struct RglVbo *x, const struct Core *c, ULONG first, ULONG n, ULONG count)
{
    if (first > 0x7fffffffUL)
        return 0;                       /* (its error) */
    if (n <= x->split_min)
        return 1;
    return (!c->wide_on && n <= 0xffffUL && count <= 0xffffUL
            && n * (VBO_VD * 4) + count * 2 + 64 <= c->stream_size) ? 1UL : 0UL;
}

static MGLDispatchTable *Table(void)
{
    MGLDispatchTable *t;

    t = Shell_TaskTable();
    return (t != NULL) ? t : (MGLDispatchTable *) &MiniGLDispatchTable;
}

/* elements with n vertices from first on locked for this draw */
static void Locked(struct Rgl *r, struct RglVbo *x, GLenum mode, GLsizei count, GLenum type,
                   const GLvoid *list, ULONG first, ULONG n)
{
    struct Core *c;
    MGLDispatchTable *t;

    c = &r->core;
    if (Whole(x, c, first, n, (ULONG) count))
    {
        c->lk_valid = 0;
        c->lock_first = (LONG) first;
        c->lock_count = (LONG) n;
        Go(r, mode, count, type, list);
        c->lock_count = 0;
        c->lk_valid = 0;
        return;
    }
    t = Table();
    t->GLLockArrays((GLcontext) r, first, (GLsizei) n);
    Go(r, mode, count, type, list);
    t->GLUnlockArrays((GLcontext) r);
}

/* The program's own lock, its vertices in static buffers (indices: the list,
 * too): 0 if it reaches past them */
static ULONG OwnLock(struct Rgl *r, struct RglVbo *x, GLenum mode, GLsizei count, GLenum type,
                     const GLvoid *list, ULONG gen, ULONG indices)
{
    struct Core *c;
    struct Hold h;

    c = &r->core;
    if (!Fits(x, (ULONG) c->lock_first + (ULONG) c->lock_count - 1))
        return 0;
    Take(c, &h, KEY(gen), indices);
    Go(r, mode, count, type, list);
    Back(c, &h);
    return 1;
}

/* The vertices to keep on the card for a list that is read: lo .. hi, or
 * more. NULL: no block, the old way */
static struct VboBlock *Block(struct RglVbo *x, const struct Core *c, const void *list, ULONG count,
                              ULONG *lo, ULONG *hi)
{
    struct VboBlock *e;
    ULONG l, h, more, n;

    if (x->block == NULL)
    {
        x->block = (struct VboBlock *) AllocVec(VBO_BLOCKS * sizeof(*e), MEMF_ANY | MEMF_CLEAR);
        if (x->block == NULL)
            return NULL;
    }
    n = (ULONG) list;
    e = &x->block[(((ULONG) c->va.ptr >> 4) ^ (n >> 3) ^ (n >> 9)) & (VBO_BLOCKS - 1)];
    l = (*lo < e->lo) ? *lo : e->lo;
    h = (*hi > e->hi) ? *hi : e->hi;
    if (e->at != (const void *) c->va.ptr || e->list != list || h - l >= VBO_GROWN || !Fits(x, h))
    {
        /* another list, or too wide: this draw's range (the debt stays: two
         * lists that take turns in one entry pay for it) */
        e->at = (const void *) c->va.ptr;
        e->list = list;
        e->lo = *lo;
        e->hi = *hi;
    }
    else if (l != e->lo || h != e->hi)
    {
        /* a quarter more to the side it grew to: a range that creeps up
         * is sent a few times, not at each step */
        more = (h - l) >> 2;
        if (l != e->lo)
            l = (l > more) ? l - more : 0;
        if (h != e->hi)
        {
            while (more != 0 && (h + more > 0xffffUL || !Fits(x, h + more)))
                more >>= 1;
            h += more;
        }
        e->lo = l;
        e->hi = h;
    }
    n = e->hi - e->lo + 1;
    if (e->debt > n || !Whole(x, c, e->lo, n, count))
    {
        e->debt -= (e->debt < count * 4) ? e->debt : count * 4;
        return NULL;
    }
    *lo = e->lo;
    *hi = e->hi;
    return e;
}

/* Static arrays, a list that is read: 0, not drawn. A vertex sent costs 3 us, an
 * index the slow way 11 (autolock.c): four vertices of the debt */
static ULONG Read(struct Rgl *r, struct RglVbo *x, GLenum mode, GLsizei count, const GLvoid *list,
                  ULONG lo, ULONG hi)
{
    struct Core *c;
    struct VboBlock *e;
    struct Hold h;
    ULONG bytes, pays;

    c = &r->core;
    e = Block(x, c, list, (ULONG) count, &lo, &hi);
    if (e == NULL)
        return 0;
    bytes = c->stat_stream_bytes;
    Take(c, &h, KEY(x->gen), 0);
    Locked(r, x, mode, count, GL_UNSIGNED_SHORT, list, lo, hi - lo + 1);
    Back(c, &h);
    pays = (ULONG) count * 4;
    if (c->stat_stream_bytes - bytes > (ULONG) count * 2 + 4)
        e->debt += hi - lo + 1;         /* not the list alone */
    else
        e->debt -= (e->debt < pays) ? e->debt : pays;
    return 1;
}

/* where the arrays' static key is of use */
static ULONG Keyed(const struct Core *c)
{
    return (c->ucache_on && !c->no_ucache && !c->wide_on && !IN_BEGIN(c)) ? 1UL : 0UL;
}

/* no element buffer: the list is the program's */
static void FromMemory(struct Rgl *r, struct RglVbo *x, GLenum mode, GLsizei count, GLenum type,
                       const GLvoid *list)
{
    struct Core *c;
    ULONG lo, hi, draws;

    c = &r->core;
    /* (in a lock the program's own hints key the list, too) */
    if (count >= VBO_LEAST && count <= 0xffffL && type == GL_UNSIGNED_SHORT && list != NULL
        && mode <= GL_POLYGON && mode != GL_LINE_LOOP && c->pm_mask == 0
        && (c->lock_count == 0 || !c->static_arrays) && Keyed(c) && Static(x, c))
    {
        if (c->lock_count != 0)
        {
            if (OwnLock(r, x, mode, count, type, list, x->gen, 0))
                return;
        }
        else
        {
            if (!Given(x, count, &lo, &hi))
                Scan(list, type, (ULONG) count, &lo, &hi);
            draws = c->stat_lock_draws;
            if (Fits(x, hi) && Read(r, x, mode, count, list, lo, hi))
            {
                if (c->stat_lock_draws != draws)
                    FetchAttribs(c, ((const UWORD *) list)[count - 1]);     /* as Core_AutoDone */
                return;
            }
        }
    }
    Plain((GLcontext) r, mode, count, type, list);
}

static void Note(struct RglVbo *x, struct V31Buf *b, ULONG mode, ULONG count, const UBYTE *list, ULONG key,
                 ULONG lo, ULONG n, struct VboGroup *g);

/* A draw with an element buffer bound, or an array in a buffer: what
 * V31_Ebo_GLDrawElements leaves */
static VBO_COLD void Elements(GLcontext context, GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    struct Rgl *r;
    struct RglVbo *x;
    struct V31Buf *b;
    struct Core *c;
    struct Hold h;
    const GLvoid *list;
    ULONG off, shift, lo, hi, gen, still, draws, bytes;

    r = (struct Rgl *) context;
    x = r->vbo;
    if ((b = x->eb) == NULL)
    {
        FromMemory(r, x, mode, count, type, indices);
        return;
    }
    if (count < 0)
    {
        Err(r, GL_INVALID_VALUE, "glDrawElements");
        return;
    }
    if (type == GL_UNSIGNED_SHORT)
        shift = 1;
    else if (type == GL_UNSIGNED_INT)
        shift = 2;
    else if (type == GL_UNSIGNED_BYTE)
        shift = 0;
    else
    {
        Err(r, GL_INVALID_ENUM, "glDrawElements (element buffer)");
        return;
    }
    /* the indices must lie in the buffer (else the draw would read past it) */
    off = (ULONG) indices;
    if (b->data == NULL || b->mapped || off > b->size || ((b->size - off) >> shift) < (ULONG) count)
    {
        Err(r, GL_INVALID_OPERATION, "glDrawElements (element buffer)");
        return;
    }
    list = (const GLvoid *) (b->data + off);
    if (count == 0)
    {
        Go(r, mode, count, type, list);
        return;
    }
    c = &r->core;
    still = 0;
    gen = 0;
    if (Keyed(c))
    {
        Listed(x, b, LISTED(c, off));
        still = Static(x, c);
        gen = (b->gen > x->gen) ? b->gen : x->gen;
    }
    if (c->lock_count != 0)
    {
        /* the program's own lock holds the arrays */
        if (!still || (!b->st && c->static_arrays)
            || !OwnLock(r, x, mode, count, type, list, b->st ? gen : x->gen, b->st))
            Go(r, mode, count, type, list);
        return;
    }
    /* (a static list's range is found once, for the next draw's way) */
    if (b->st || !still || !Given(x, count, &lo, &hi))
        Range(c, b, off, (ULONG) count, type, &lo, &hi);
    if (still && hi <= 0xffffUL && Fits(x, hi))
    {
        if (b->st)
        {
            draws = c->stat_lock_draws;
            bytes = c->stat_stream_bytes;
            Take(c, &h, KEY(gen), 1);
            Locked(r, x, mode, count, type, list, lo, hi - lo + 1);
            Back(c, &h);
            if (type != GL_UNSIGNED_SHORT)
                return;
            c->lk_valid = 1;            /* (nothing is drawn from it, but the next one may be a part) */
            /* too many vertices for Alone, but not for the cache: a draw like its own, if it
             * was one and sent nothing (then it was array.c's DrawCached, which looked its
             * vertices up. In pieces, or with more coordinates, they are always sent) */
            if (hi - lo + 1 > x->split_min && (x->checked | x->many) != 0
                && (r->tab_hooks & GROUPS) == 0 && c->stat_lock_draws - draws == 1
                && c->stat_stream_bytes == bytes)
                Note(x, b, mode, (ULONG) count, (const UBYTE *) list, KEY(gen), lo, hi - lo + 1, NULL);
            return;
        }
        if (type == GL_UNSIGNED_SHORT && count <= 0xffffL && Read(r, x, mode, count, list, lo, hi))
            return;
    }
    /* as up to 0.77: the vertices of the range by their bytes, or each time */
    Locked(r, x, mode, count, type, list, lo, hi - lo + 1);
}

/* --- a mesh in parts ---------------------------------------------------------------------- */

/* A list on the card is right for every lock of the same range (its indices count
 * from the first vertex, its key has the number): so a list drawn with other
 * arrays, a figure's next pose, is found where it is */
#define GROUP_ID(lo, hi)    ((((lo) << 16) | (hi)) + 1)     /* (hi is 0xfffe at most) */

/* what a part's draw takes off its group's debt */
#define PAYS(e)     ((e)->hi - (e)->lo + VBO_PAYS)

/* e's vertices into g's. 0: too many together, or past top, the last vertex the
 * arrays have */
static ULONG Widen(struct VboGroup *g, const struct VboRange *e, ULONG top)
{
    ULONG l, h;

    l = (e->lo < g->lo) ? e->lo : g->lo;
    h = (e->hi > g->hi) ? e->hi : g->hi;
    if (h > top || h - l >= VBO_WIDEST)
        return 0;
    g->lo = l;
    g->hi = h;
    return 1;
}

/* the part in front of this one has gone on its own, and its vertices are not g's */
#define LEFT_OUT(b, g) \
    ((b)->recent->stamp == (b)->writes && ((b)->recent->lo >> VBO_WINDOW) == (g)->window \
     && ((b)->recent->lo < (g)->lo || (b)->recent->hi > (g)->hi))

/* g's range, now that it has to have e: with the list drawn before it (was not 0:
 * by the same arrays), and all the lists of b that were read with the arrays at
 * this place. 0: not with e */
static ULONG Cover(const struct RglVbo *x, const struct V31Buf *b, struct VboGroup *g, struct VboRange *e, ULONG was)
{
    const struct VboFrom *f;
    struct VboRange *o;
    ULONG top, on, i, lo, hi, more;

    top = 0xfffeUL;
    for (on = x->on, f = x->from; on != 0; on >>= 1, f++)
        if ((on & 1) != 0 && (f->room - 1) / f->step < top)
            top = (f->room - 1) / f->step;
    if (g->id == 0 || g->hi > top)
    {
        g->id = 0;                      /* (new, or the arrays are shorter now) */
        g->lo = e->lo;
        g->hi = e->hi;
    }
    lo = g->lo;
    hi = g->hi;
    if (!Widen(g, e, top))
        return 0;
    e->group = g;
    if (was != 0 && LEFT_OUT(b, g) && Widen(g, b->recent, top))
        b->recent->group = g;
    for (i = 0, o = b->range; i < b->range_size; i++, o++)
        if (o->stamp == b->writes && o->at == g->at && o->type == GL_UNSIGNED_SHORT
            && (o->lo >> VBO_WINDOW) == g->window && Widen(g, o, top))
            o->group = g;               /* (the first part, too: it has gone on its own) */
    if (g->id != 0 && (g->lo != lo || g->hi != hi))
    {
        /* one that grows is sent again each time: a quarter more to that side.
         * (Not while its lists are read for the first time: all of them are
         * known when it is sent) */
        more = g->sent ? (g->hi - g->lo) >> 2 : 0;
        if (g->hi - g->lo + more * 2 < VBO_WIDEST)
        {
            if (g->lo != lo)
                g->lo = (g->lo > more) ? g->lo - more : 0;
            if (g->hi != hi)
                g->hi = (top - g->hi > more) ? g->hi + more : top;
        }
    }
    g->id = GROUP_ID(g->lo, g->hi);
    return 1;
}

/* The mesh that list e of buffer b is a part of (after Static): the lists drawn
 * with the arrays at this place, whose vertices together are few enough for
 * one block. vb: bytes of a vertex. was: core.lk_valid; 0: a mesh begins, else
 * it is drawn in parts, for sure. torn: the part before this one had other values,
 * another unit, a normal. One block would go to the card for each of them, and each
 * part has its own there already: no block for such a mesh in the next frames.
 * NULL: e goes on its own (with e->group NULL, too, Alone draws it the next time) */
static struct VboGroup *Group(struct RglVbo *x, const struct Core *c, const struct V31Buf *b, struct VboRange *e,
                              ULONG vb, ULONG was, ULONG torn)
{
    struct VboGroup *g;
    struct VboGroup *old;
    const struct VboGroup *like;
    ULONG window, i, n, id;

    window = e->lo >> VBO_WINDOW;
    g = e->group;
    like = (g != NULL && g->window == window) ? g : NULL;
    if (g == NULL || g->at != (const void *) c->va.ptr || g->window != window)
    {
        if (x->group == NULL)
        {
            if (was == 0)
                return NULL;
            x->group = (struct VboGroup *) AllocVec(VBO_GROUPS * sizeof(*g), MEMF_ANY | MEMF_CLEAR);
            if (x->group == NULL)
                return NULL;
        }
        n = (ULONG) c->va.ptr;
        n = (n >> 4) ^ (n >> 11) ^ (window * 5);
        old = NULL;
        for (i = 0; i < 4; i++)
        {
            g = &x->group[(n + i) & (VBO_GROUPS - 1)];
            if (g->at == (const void *) c->va.ptr && g->window == window)
                break;
            if (old == NULL || x->serial - g->used > x->serial - old->used)
                old = g;
        }
        if (i == 4)
        {
            e->group = NULL;
            if (was == 0 && like == NULL)
                return NULL;
            g = old;
            if (g != like)
            {
                g->id = 0;
                g->alone = 0;
            }
            g->at = (const void *) c->va.ptr;
            g->window = window;
            g->debt = 0;
            g->often = 0;
            g->learn = 0;
            g->sent = 0;
            g->loose = 0;
        }
        /* its list is one of a mesh's, with other arrays: that one's range, if it has all of this one */
        if (like != NULL && like != g && like->id != 0 && e->lo >= like->lo && e->hi <= like->hi
            && (g->id == 0 || (g->lo >= like->lo && g->hi <= like->hi)) && Fits(x, like->hi))
        {
            g->id = like->id;
            g->lo = like->lo;
            g->hi = like->hi;
            if (like->alone > g->alone)
                g->alone = like->alone;
        }
    }
    g->used = x->serial;
    e->group = NULL;
    if (torn)
    {
        i = c->epoch - g->torn;
        if (g->loose == 0 || i > g->loose * 4)
            g->loose = 4;
        else if (i > g->loose && g->loose < VBO_LOOSE)
            g->loose *= 2;              /* (it was tried again, and too early) */
        g->torn = c->epoch;
    }
    /* (a program: Part knows no draw under one, and one block is what is left) */
    if ((was == 0 && g->alone >= VBO_ALONE)
        || (g->loose != 0 && c->epoch - g->torn <= g->loose && (x->r->tab_hooks & GROUPS) == 0))
        return NULL;
    id = g->id;
    if (id == 0 || e->lo < g->lo || e->hi > g->hi || !Fits(x, g->hi) || ((was == 0) ? g->learn : LEFT_OUT(b, g)))
    {
        g->learn = 0;
        if (!Cover(x, b, g, e, was))
            return NULL;
        if (g->id != id && was != 0)
        {
            /* the mesh is on its way for the first time, and its next list is
             * not known yet, either: one block when it begins again */
            g->learn = 1;
            return NULL;
        }
    }
    n = g->hi - g->lo + 1;
    if (n * vb > c->ucache_size / 4 || n * vb + e->count * 2 + VBO_ALIGN > c->stream_size)
        return NULL;                    /* (or the core would draw vertex by vertex) */
    e->group = g;
    if (c->stream_pos + n * vb + e->count * 2 + VBO_ALIGN > c->stream_size)
    {
        /* array.c would wait for the card and begin the stream anew, even if
         * nothing has to be sent. (In a lock of the program's it does.) Not for
         * a few parts */
        if (++x->narrow < VBO_NARROW)
            return NULL;
        x->narrow = 0;
    }
    if (g->debt > n * 2)
    {
        /* sent again and again for the sake of a few parts: those alone, until
         * they have paid */
        g->debt -= (g->debt < PAYS(e)) ? g->debt : PAYS(e);
        return NULL;
    }
    return g;
}

/* Where does a list lie on the card that was drawn with n vertices from lo on
 * locked, whole of its indices? (array.c DrawCached's key and ULook's slots. With
 * another key there this finds nothing, and the draws go the long way as before.)
 * 0: not there */
static ULONG Placed(const struct Core *c, ULONG *slot, ULONG *k1, ULONG *k2, ULONG key, ULONG whole,
                    const UBYTE *list, ULONG lo, ULONG n)
{
    const struct CoreUEntry *u;
    ULONG h1, h2, s, i, q;

    h1 = 2166136261UL ^ 0x53544932UL ^ key ^ lo;
    h2 = 0x53544932UL ^ n;
    UMIX(h1, h2, whole);
    UMIX(h1, h2, (ULONG) (unsigned long) list);
    UMIX(h1, h2, (ULONG) (((unsigned long) list >> 16) >> 16));
    s = h1 ^ (h1 >> 11) ^ (h2 >> 17);
    for (i = 0; i < 4; i++, s++)
    {
        q = c->uslot[s & c->uslot_mask];
        if (q == 0)
            continue;
        u = &c->uq[q - 1];
        if (u->h1 == h1 && u->h2 == h2)
        {
            *slot = s;
            *k1 = h1;
            *k2 = h2;
            return 1;
        }
    }
    return 0;
}

/* the longest list that goes with n vertices of vd dwords */
#define MOST(c, n, vd)  (((c)->stream_size - VBO_ALIGN - (n) * (vd) * 4) / 2)

/* a mode's bits for the card */
#define PRIM(mode)  (Vtx_HwPrim(mode) | R_VF_COLOR_ORDER_RGBA | R_VF_TCL_OUTPUT_VTX_ENABLE)

/* The current values that are in the vertices on the card (array.c LockCurrent) */
#define VALUES(c, units) \
    (((c)->ca.enabled || (c)->lk_color == (c)->cur_color) && (!(c)->vnorm || (c)->na.enabled) \
     && (((units) & 1) == 0 || (c)->ta[0].enabled \
         || ((c)->lk_st[0][0] == (c)->cur_st[0][0] && (c)->lk_st[0][1] == (c)->cur_st[0][1])) \
     && (((units) & 2) == 0 || (c)->ta[1].enabled \
         || ((c)->lk_st[1][0] == (c)->cur_st[1][0] && (c)->lk_st[1][1] == (c)->cur_st[1][1])))

/* --- a draw that goes as before ------------------------------------------------------------ */

static struct VboSet *Set(struct RglVbo *x, const struct Core *c);

/* number n's place in a table of 2 to the power of bits. From all of its bits: buffers
 * may differ in a few high ones only. And mixed twice: with one factor the
 * addresses of 32 meshes in one buffer, 3072 bytes each, came to five places */
#define PLACE(n, bits) \
    n *= 0x9e3779b1UL; \
    n ^= n >> 15; \
    n *= 0x85ebca6bUL; \
    n >>= 32 - (bits);

/* a draw's in x->draw: there, or in one of the three beside it (^ 1, 2, 3) */
#define DRAW_AT(n, list, count, kind, color, set) \
    n = ((ULONG) (unsigned long) (list) ^ ((ULONG) (count) << 16) ^ ((kind) << 3) ^ (color)) + ((set) << 21); \
    PLACE(n, VBO_DRAW_BITS)

/* The cache's slot of the block at gpu, a draw's of just now: ~0 there is none.
 * (array.c: from the oldest entry on they lie in the ring's order, from
 * ucache_pos on. Were it not so, one would not be found) */
static ULONG Slot(const struct Core *c, ULONG gpu)
{
    const struct CoreUEntry *u;
    ULONG pos, at, lo, hi, i, d;

    pos = gpu - c->heap.gpu - c->ucache_off;
    if (pos >= c->ucache_size)
        return 0xffffffffUL;
    at = (pos >= c->ucache_pos) ? pos - c->ucache_pos : pos + c->ucache_size - c->ucache_pos;
    lo = 0;
    hi = c->uq_n;
    while (lo < hi)
    {
        i = (lo + hi) >> 1;
        u = &c->uq[(c->uq_head + i) & c->uq_mask];
        if (u->pos == pos)
            return (u->epoch == c->epoch && c->uslot[u->slot & c->uslot_mask] == u - c->uq + 1) ? u->slot : 0xffffffffUL;
        d = (u->pos >= c->ucache_pos) ? u->pos - c->ucache_pos : u->pos + c->ucache_size - c->ucache_pos;
        if (d < at)
            lo = i + 1;
        else
            hi = i;
    }
    return 0xffffffffUL;
}

/* The core has drawn a list of static buffer b with n vertices from lo on
 * locked, all of it from what was on the card already (g: they are its block).
 * Noted, for Part: the next time without a key. Where other draws of these frames
 * have all of its places, it goes on as it did: with more draws in a frame than
 * places, each would take that of one that comes again soon, and none be found */
static VBO_COLD void Note(struct RglVbo *x, struct V31Buf *b, ULONG mode, ULONG count, const UBYTE *list, ULONG key,
                          ULONG lo, ULONG n, struct VboGroup *g)
{
    struct Core *c;
    struct VboSet *s;
    struct VboDraw *o;
    struct VboDraw *p;
    struct VboDraw d;
    const struct CoreUEntry *u;
    ULONG units, i, k;

    c = &x->r->core;
    if (x->draw == NULL)
    {
        if (x->no_draws)
            return;
        x->draw = (struct VboDraw *) AllocVec(VBO_DRAWS * sizeof(*o), MEMF_ANY | MEMF_CLEAR);
        x->sets = (struct VboSet *) AllocVec(VBO_SETS * sizeof(*s), MEMF_ANY | MEMF_CLEAR);
        if (x->draw == NULL || x->sets == NULL)
        {
            if (x->draw != NULL)
                FreeVec(x->draw);
            if (x->sets != NULL)
                FreeVec(x->sets);
            x->draw = NULL;
            x->sets = NULL;
            x->no_draws = 1;
            return;
        }
    }
    /* (all the normals one: the core packs them anew) */
    if (c->lk_valid == 0 || (c->vnorm && !c->na.enabled) || (s = Set(x, c)) == NULL)
        return;
    if (s->number == 0)
    {
        /* arrays that come once say nothing */
        if (!s->twice)
        {
            s->twice = 1;
            return;
        }
        s->number = ++x->set_last;
    }
    units = c->lk_units & 3;
    d.list = list;
    d.count = count;
    d.color = c->ca.enabled ? 0 : c->lk_color;
    d.set = s->number;
    d.gen = b->gen;
    for (i = 0; i < 2; i++)
    {
        d.st[i][0] = R2_FBITS(c->lk_st[i][0]);
        d.st[i][1] = R2_FBITS(c->lk_st[i][1]);
        if (c->ta[i].enabled)
            units &= ~(1UL << i);       /* (those without an array) */
    }
    d.kind = c->lk_units | (mode << 16);
    DRAW_AT(i, list, count, d.kind, d.color, d.set)
    d.kind |= units << 24;
    p = NULL;
    for (k = 0; k < 4; k++)
    {
        o = &x->draw[i ^ k];
        if (o->list == list && o->count == count && o->kind == d.kind && o->color == d.color && o->set == d.set)
        {
            p = o;                      /* its old one */
            break;
        }
        if (p == NULL && (o->list == NULL || c->epoch - o->epoch > VBO_KEPT))
            p = o;
    }
    if (p == NULL)
        return;
    d.whole = Vtx_Whole(mode, count);
    if (!Placed(c, &d.lslot, &d.l1, &d.l2, key, d.whole, list, lo, n) || (d.vslot = Slot(c, c->lk_gpu)) == 0xffffffffUL)
        return;
    u = &c->uq[c->uslot[d.vslot & c->uslot_mask] - 1];
    d.v1 = u->h1;
    d.v2 = u->h2;
    d.n = n;
    d.prim = PRIM(mode);
    d.vd = 4 + c->x_vdw + (c->lk_units & 1) * 2 + (c->lk_units & 2);
    d.most = (g != NULL) ? MOST(c, n, d.vd) : 0;
    if (u->ndw != n * d.vd)
        return;
    d.epoch = c->epoch;
    d.group = g;
    d.hold = (g != NULL) ? g->id : 0;
    *p = d;
}

/* What Part leaves, the first part of a mesh, and a draw under a vertex program:
 * through the core, and the vertices stay for the next part */
static VBO_COLD void Hold(GLcontext context, GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    struct Rgl *r;
    struct RglVbo *x;
    struct V31Buf *b;
    struct V31Buf *s;
    struct VboRange *e;
    struct VboGroup *g;
    struct Core *c;
    struct Hold h;
    ULONG off, lo, hi, n, gen, units, was, few, torn, held, hooks, draws, bytes, on, i, k;

    r = (struct Rgl *) context;
    c = &r->core;
    x = r->vbo;
    b = x->eb;
    off = (ULONG) indices;
    hooks = r->tab_hooks & GROUPS;
    if (b == NULL || !b->st || type != GL_UNSIGNED_SHORT || count <= 0 || count > 0xffffL || mode > GL_POLYGON
        || mode == GL_LINE_LOOP || (hooks & ~GROUP_VP) != 0 || c->lock_count != 0 || !Keyed(c)
        || off > b->size || ((b->size - off) >> 1) < (ULONG) count)
        goto slow;
    e = (b->range != NULL) ? Entry(b, off, (ULONG) count, type) : NULL;
    if (e == NULL || e->stamp != b->writes)
    {
        if (c->lk_valid == 0)
            goto slow;                  /* (Elements reads it, and notes it) */
        e = Known(c, b, off, (ULONG) count, type, &lo, &hi);
        if (e == NULL)
            goto slow;
    }
    was = c->lk_valid;
    units = Core_UnitsOn(c);            /* (a texture that is sent may wait for the card) */
    /* (another unit, or a normal: then an array is read that was not) */
    held = ((c->lk_valid & VBO_HELD) != 0 && c->lk_units == (units | (c->vnorm << 8)) && VALUES(c, units)
            && e->lo >= x->hold_lo && e->hi <= x->hold_hi
            && e->count <= x->hold_most) ? 1UL : 0UL;
    if (held)
    {
        /* another list, or its block has gone: the core sees to both */
        g = x->hold_group;
        lo = x->hold_lo;
        hi = x->hold_hi;
        gen = x->hold_gen;
        x->hold_draws++;
        x->hold_pays += PAYS(e);
    }
    else
    {
        few = (was == VBO_HELD && x->hold_draws == 0) ? 1UL : 0UL;
        torn = (was != 0 && hooks == 0 && (c->lk_units != (units | (c->vnorm << 8)) || !VALUES(c, units)))
             ? 1UL : 0UL;
        Settle(x);
        c->lk_valid = 0;
        if (!Static(x, c))
        {
            x->serial -= 2;             /* Elements counts this draw */
            goto slow;
        }
        gen = x->gen;
        g = NULL;
        if (was == 0)
            x->apart = 0;
        if (x->apart != 0)
            x->apart--;                 /* (under a program; else V31_Ebo_GLDrawElements) */
        else
        {
            /* (a current value that is another one with each part: the mesh is
             * not sent for each of them) */
            if (was == 0 || torn || VALUES(c, units))
            {
                g = Group(x, c, b, e, (4 + c->x_vdw + (units & 1) * 2 + (units & 2)) * 4, was, torn);
                if (g != NULL && was != 0 && b->recent->stamp == b->writes && !LEFT_OUT(b, g))
                    b->recent->group = g;       /* (the one before it, on its own: with it the next time) */
                b->recent = &no_range;  /* (it may be one of the group's: here the next time) */
            }
            if (was != 0 && (g == NULL || few))
            {
                /* nothing gained: none, 2, 6, 14, 30 of the next ones without a try */
                if (x->poor < 5)
                    x->poor++;
                x->apart = (1UL << x->poor) - 2;
            }
        }
        if (g != NULL)
        {
            lo = g->lo;
            hi = g->hi;
            g->debt -= (g->debt < PAYS(e)) ? g->debt : PAYS(e);
        }
        else
        {
            lo = e->lo;
            hi = e->hi;
            if (!Fits(x, hi) || !Whole(x, c, lo, hi - lo + 1, (ULONG) count))
            {
                x->serial -= 2;
                goto slow;
            }
        }
    }
    Listed(x, b, LISTED(c, off));
    if (b->gen > gen)
        gen = b->gen;                   /* (both keys carry it) */
    n = hi - lo + 1;
    draws = c->stat_lock_draws;
    bytes = c->stat_stream_bytes;
    Take(c, &h, KEY(gen), 1);
    c->lock_first = (LONG) lo;
    c->lock_count = (LONG) n;
    if (hooks == 0 || !VProg_Prepare(c))
        Core_DrawElements(c, mode, (LONG) count, type, b->data + off);
    c->lock_count = 0;
    Back(c, &h);
    if (c->error != 0)
        Noted(r, type);
    if (c->stat_lock_draws == draws || c->lk_valid == 0)
        return;
    if (!held && hooks == 0 && c->stat_stream_bytes == bytes)
        Note(x, b, mode, (ULONG) count, b->data + off, KEY(gen), lo, n, g);
    if (g == NULL)
        return;                         /* (lk_valid 1: the next one is a part) */
    if (c->stat_stream_bytes - bytes > (ULONG) count * 2 + 4)
    {
        g->debt += n;                   /* not the list alone */
        g->sent = 1;
        if (g->debt > n * 2)
        {
            /* (one that does not stay there, whatever is paid: array.c has no key for
             * each layout. Tried again after twice as much each time) */
            g->debt <<= g->often;
            if (g->often < VBO_OFTEN)
                g->often++;
        }
    }
    else if (g->debt == 0)
        g->often = 0;
    if (!held)
    {
        g->alone++;                     /* (Settle) */
        x->hold = g->id;
        x->hold_group = g;
        x->hold_lo = lo;
        x->hold_hi = hi;
        x->hold_n = n;
        x->hold_gen = x->gen;
        for (on = x->on, i = 0, k = 0; on != 0; on >>= 1, i++)
            if ((on & 1) != 0)
            {
                s = x->from[i].b;
                if (s->seen == x->serial)
                {
                    s->seen++;          /* (each once: not equal the next time) */
                    x->hold_bufs[k++] = s;
                }
            }
        for (i = 0; i < k; i++)
            x->hold_bufs[i]->seen--;
        while (k < VBO_ARRAYS)
            x->hold_bufs[k++] = NULL;
        x->hold_buf = x->hold_bufs;
        x->hold_set = 0;
    }
    x->hold_vd = 4 + c->x_vdw + (c->lk_units & 1) * 2 + (c->lk_units & 2);
    x->hold_most = MOST(c, n, x->hold_vd);
    c->lk_valid = VBO_HELD;
    /* (the first part's is known from the last time. If its block has gone since,
     * Part finds that out, and comes here for it) */
    if (held || e->hold != g->id || e->mode != mode)
    {
        e->mode = mode;
        e->whole = Vtx_Whole(mode, e->count);
        e->prim = PRIM(mode);
        e->hold = Placed(c, &e->slot, &e->h1, &e->h2, KEY(gen), e->whole, b->data + off, lo, n) ? g->id : 0;
    }
    if (*b->link != e)
        *b->link = e;
    b->link = &e->next;
    return;
slow:
    Elements(context, mode, count, type, indices);
}

/* array k, if it is on: in a static buffer, vertex hi too? (room is 0 while
 * there is none) */
#define FROM(a, k) \
    if ((a).enabled) \
    { \
        f = &x->from[k]; \
        if (hi * f->step >= f->room) \
            goto other; \
        s = f->b; \
        if (!s->st) \
            goto other; \
        if (s->gen > gen) \
            gen = s->gen; \
        if (s->seen != serial) \
        { \
            s->seen = serial; \
            s->draws++; \
        } \
    }

void Vbo_Again(void)
{
    struct RglVbo *o;
    MGLDispatchTable *t;

    t = Shell_TaskTable();
    Forbid();
    for (o = vbo_list; o != NULL && o->table != t; o = o->next)
        ;
    Permit();
    if (o != NULL && t != NULL)
        Rgltab_TableReset(o->r);
}

void Vbo_FreeBuf(struct RglVbo *x, struct V31Buf *b)
{
    if (b->hot != 0)
    {
        /* for the next new one (Vbo_Storage) */
        if (x->freed_n == 0 || b->hot > x->freed_hot)
            x->freed_hot = b->hot;
        x->freed_n++;
    }
    if (b->data != NULL)
        FreeVec(b->data);
    if (b->range != NULL)
        FreeVec(b->range);
    FreeVec(b);
}

/* Alone and what follows it, and InLock and all behind it (below): each at this place
 * among the 128 sets of the 68060's code cache, beside the core's draw. By traces of
 * GLBench's small draws under hints and from buffers, its meshes in parts, the car
 * and The Valley, with both at some hundred places and the program's own code at
 * eight for each: 0.8 % on average above what each has at its own best place (the
 * worst 4 %), before 7.9 % (27 %). 244 is for a rglvbo.o whose code begins at $674
 * (mod $800) in minigl.map. When the code before this file gets longer by n bytes,
 * the fill has to be n (mod 2048) less, or small draws lose more than they had won
 * (in the traces up to half as slow again). Vbo_Fill1 the same when Alone's part does */
CORE_FILL(Vbo_Fill0, 244)

static void Part(GLcontext context, GLenum mode, GLsizei count, GLenum type, const GLvoid *indices);

/* What Part leaves (a 16 bit list in a static buffer, no lock): a draw on its own, by
 * keys, where all it needs is known: arrays in static buffers, a list drawn before,
 * no hints of the program's, no group of the table's. The others: Hold, for a part of
 * a mesh, and Elements */
static VBO_COLD void Alone(GLcontext context, GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    struct Core *c;
    struct RglVbo *x;
    struct V31Buf *b;
    struct V31Buf *s;
    struct VboRange *e;
    const struct VboFrom *f;
    ULONG gen, hi, n, serial, was, bytes, checked;

    c = (struct Core *) context;
    x = ((struct Rgl *) context)->vbo;
    b = x->eb;
    checked = x->checked;
    n = 0;
    if (c->lk_valid != 0)
    {
        /* nothing has changed an array since the last draw */
        n = x->apart;
        if (n == 0 || (((struct Rgl *) context)->tab_hooks & GROUPS) != 0)
            goto hold;
        x->apart = n - 1;               /* (one that has no use of it) */
        c->lk_valid = 0;
    }
    e = b->recent;
    if (e->off != (ULONG) indices || e->count != (ULONG) count)
    {
        if (b->range == NULL)
            goto slow;
        e = Entry(b, (ULONG) indices, (ULONG) count, type);
        if (e->stamp != b->writes)
            goto slow;
        if (e->group != NULL && n == 0)
        {
            /* the first part of its mesh. Is it known? (Once: then many is set) */
            if (x->many != 0 || x->draw == NULL)
                goto hold;
            x->many = 1;
            Part(context, mode, count, type, indices);
            return;
        }
        b->recent = e;
    }
    hi = e->hi;
    n = hi - e->lo + 1;
    if ((((struct Rgl *) context)->tab_hooks & GROUPS) != 0)
        goto hold;                      /* (a vertex program) */
    if (n > x->split_min
        || (c->wide_on | c->static_arrays | c->static_indices | c->static_tag | c->dynamic_arrays) != 0)
        goto slow;
    gen = b->gen;
    serial = x->serial += 2;
    FROM(c->va, 0)
    FROM(c->ca, 1)
    FROM(c->na, 2)
    FROM(c->ta[0], 3)
    FROM(c->ta[1], 4)
    was = LISTED(c, (ULONG) indices);
    if (b->first == was)
        b->draws++;
    else if (b->first == 0)
    {
        b->first = was;
        b->draws++;
    }
    was = c->static_gen;
    bytes = c->stat_stream_bytes;
    c->static_gen = KEY(gen);
    c->static_arrays = 1;
    c->static_indices = 1;
    c->lock_first = (LONG) e->lo;
    c->lock_count = (LONG) n;
    Core_DrawElements(c, mode, count, type, b->data + (ULONG) indices);
    c->lock_count = 0;
    c->static_indices = 0;
    c->static_arrays = 0;
    c->static_gen = was;
    if (c->error != 0)
        Noted((struct Rgl *) context, type);
    if (c->lk_valid != 0)
    {
        if (c->stat_stream_bytes == bytes && (checked | x->many) != 0)
            Note(x, b, mode, (ULONG) count, b->data + (ULONG) indices, KEY(gen), e->lo, n, NULL);
        if (checked)
            c->lk_valid = 1 | VBO_SAME; /* (Part has looked at the arrays for this draw) */
    }
    return;
hold:
    Hold(context, mode, count, type, indices);
    return;
other:
    x->serial -= 2;                     /* Static counts this draw */
slow:
    Elements(context, mode, count, type, indices);
}

static void Vbo_GLDrawRangeElements(GLcontext context, GLenum mode, GLuint start, GLuint end,
                                    GLsizei count, GLenum type, const GLvoid *indices)
{
    struct RglVbo *x;

    x = (context != NULL) ? ((struct Rgl *) context)->vbo : NULL;
    if (x == NULL || x->table == NULL || end < start || count < 0)
    {
        MiniGLDispatchTable.GLDrawRangeElements(context, mode, start, end, count, type, indices);
        return;
    }
    x->range = 1;
    x->range_lo = start;
    x->range_hi = end;
    x->table->GLDrawElements(context, mode, count, type, indices);
    x->range = 0;
}

/* the list 0, 1, 2 .. n - 1; NULL: no memory */
static const UWORD *CountUp(struct RglVbo *x, ULONG n)
{
    UWORD *p;
    UBYTE *old;
    ULONG want, i;

    if (n * 2 > x->up.size)
    {
        want = 1024;
        while (want < n)
            want *= 2;
        p = (UWORD *) AllocVec(want * 2, MEMF_ANY);
        if (p == NULL)
            return NULL;
        for (i = 0; i < want; i++)
            p[i] = (UWORD) i;
        old = x->up.data;
        Vbo_Storage(x, &x->up);         /* the old one's address may come back in a buffer */
        x->up.data = (UBYTE *) p;
        x->up.size = want * 2;
        if (old != NULL)
            FreeVec(old);
    }
    x->up.first = 1;                    /* drawn */
    return (const UWORD *) (const void *) x->up.data;
}

/* the arrays from vertex first on, or where they were */
static void Shift(struct Core *c, const UBYTE **was, ULONG first, ULONG back)
{
    struct CoreArray *a;
    ULONG k;

    for (k = 0; k < VBO_ARRAYS; k++)
    {
        a = (struct CoreArray *) Arr(c, k);
        if (back)
            a->ptr = was[k];
        else
        {
            was[k] = a->ptr;
            if (a->enabled)
                a->ptr = Elem(a, first);
        }
    }
}

/* what the table's slots had before ours: for a context without buffers, one
 * of its task's that has them knows it */
static const struct RglVbo *Next(const struct RglVbo *x)
{
    MGLDispatchTable *t;

    if (x != NULL && x->table != NULL)
        return x;
    t = Shell_TaskTable();
    Forbid();
    for (x = vbo_list; x != NULL && x->table != t; x = x->next)
        ;
    Permit();
    return x;
}

static void Vbo_GLDrawArrays(GLcontext context, GLenum mode, GLint first, GLsizei count)
{
    struct Rgl *r;
    struct RglVbo *x;
    struct Core *c;
    struct Hold h;
    const struct RglVbo *o;
    const UBYTE *was[VBO_ARRAYS];
    const UWORD *list;
    MGLDispatchTable *t;
    ULONG last, draws;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    x = r->vbo;
    c = &r->core;
    last = (ULONG) first + (ULONG) count - 1;
    if (x == NULL || count < VBO_LEAST || first < 0 || mode > GL_POLYGON || mode == GL_LINE_LOOP
        || c->pm_mask != 0 || !Keyed(c) || !Static(x, c) || !Fits(x, last)
        || (c->lock_count != 0 && !Fits(x, (ULONG) c->lock_first + (ULONG) c->lock_count - 1)))
    {
        if ((o = Next(x)) != NULL)
            o->next_arrays(context, mode, first, count);
        return;
    }
    if (c->lock_count != 0)
    {
        /* the program's lock: arrayrun.c makes the list */
        Take(c, &h, KEY(x->gen), 0);
        x->next_arrays(context, mode, first, count);
        Back(c, &h);
        return;
    }
    draws = c->stat_lock_draws;
    if (Whole(x, c, 0, (ULONG) count, (ULONG) count))
    {
        if ((list = CountUp(x, (ULONG) count)) == NULL)
        {
            x->next_arrays(context, mode, first, count);
            return;
        }
        Shift(c, was, (ULONG) first, 0);
        Take(c, &h, KEY((x->up.gen > x->gen) ? x->up.gen : x->gen), 1);
        Locked(r, x, mode, count, GL_UNSIGNED_SHORT, list, 0, (ULONG) count);
        Back(c, &h);
        Shift(c, was, 0, 1);
    }
    else
    {
        /* in pieces (arraysplit.c), each a block of its own on the card */
        Shift(c, was, (ULONG) first, 0);
        Take(c, &h, KEY(x->gen), 0);
        t = Table();
        t->GLLockArrays(context, 0, count);
        x->next_arrays(context, mode, 0, count);    /* (the lock has aimed the table) */
        t->GLUnlockArrays(context);
        Back(c, &h);
        Shift(c, was, 0, 1);
    }
    if (c->stat_lock_draws != draws)
        FetchAttribs(c, last);          /* the last vertex's are the current ones, as in autolock.c */
}

static void Vbo_GLMultiDrawArrays(GLcontext context, GLenum mode, const GLint *first, const GLsizei *count,
                                  GLsizei primcount)
{
    struct RglVbo *x;
    struct Core *c;
    const struct RglVbo *o;
    ULONG still;
    GLsizei i;

    if ((c = (struct Core *) context) == NULL)
        return;
    x = ((struct Rgl *) context)->vbo;
    still = 0;
    /* (a hot buffer counts each of them, too: as many as are worth it) */
    if (x != NULL && first != NULL && count != NULL && c->pm_mask == 0 && Keyed(c))
        for (i = 0; i < primcount && i < (GLsizei) VBO_WORTH && !still; i++)
            still = Static(x, c);
    if (!still)
    {
        if ((o = Next(x)) != NULL)
            o->next_multi(context, mode, first, count, primcount);
        return;
    }
    x->serial -= 2;                     /* (counted with the first of them) */
    for (i = 0; i < primcount; i++)
        Vbo_GLDrawArrays(context, mode, first[i], count[i]);
}

/* --- the table's slots ------------------------------------------------------------------- */

/* glDrawElements' is V31_Ebo_GLDrawElements all along: V31_Want answers with
 * the EBO group while the context has buffers */
void Vbo_Aim(MGLDispatchTable *t)
{
    struct RglVbo *o;
    BOOL ours;

    if (t->GLDrawArrays == Vbo_GLDrawArrays)
        return;
    ours = FALSE;
    Forbid();
    for (o = vbo_list; o != NULL; o = o->next)
        if (o->table == t)
        {
            o->next_arrays = t->GLDrawArrays;
            o->next_multi = t->GLMultiDrawArrays;
            ours = TRUE;
        }
    Permit();
    if (ours)
    {
        t->GLDrawArrays = Vbo_GLDrawArrays;
        t->GLMultiDrawArrays = Vbo_GLMultiDrawArrays;
    }
}

/* Core_SetStateHook's function from the first buffer bound on. A mesh whose parts
 * are lit and not lit in turn, or have a sphere map, switches the normals on and
 * off for each of them (c->vnorm), and rgltable.c looked at every context, asked
 * for all the groups and set all the slots again: 1700 cycles by a count, 68 times
 * a frame in GLBench's Car Showroom. Nothing else can have changed if the
 * table does not have what vnorm says: who turns another group on calls this at
 * once, and then the normals are as the table has them. One context, its own task
 * and no list on the way: four slots */
static void Vbo_Sync(struct Core *c)
{
    struct Rgl *r;
    struct RglVbo *x;
    MGLDispatchTable *t;
    ULONG lit;

    r = (struct Rgl *) c;
    x = r->vbo;
    lit = c->vnorm ? GROUP_LIT : 0UL;
    if (r->tab_hooks != ((lit ^ GROUP_LIT) | GROUP_EBO) || x == NULL || (t = x->table) == NULL
        || r->tab_table != t || r->next != NULL || rgl_list != r || c->pm_mask != 0 || r->split_lock
        || (c->vp != NULL && (c->vp->enabled || c->vp->fs_enabled)) || x->task != FindTask(NULL)
        || Rgldl_Recording(r))
    {
        Rgltab_Sync(c);
        return;
    }
    r->tab_hooks = lit | GROUP_EBO;
    if (lit)
    {
        t->GLVertex4f = Rgltab_LitVertex4f;
        t->GLVertex3fv = Rgltab_LitVertex3fv;
        t->GLNormal3f = Rgltab_LitNormal3f;
        t->GLNormal3fv = Rgltab_LitNormal3fv;
    }
    else
    {
        t->GLVertex4f = MiniGLDispatchTable.GLVertex4f;
        t->GLVertex3fv = MiniGLDispatchTable.GLVertex3fv;
        t->GLNormal3f = MiniGLDispatchTable.GLNormal3f;
        t->GLNormal3fv = MiniGLDispatchTable.GLNormal3fv;
    }
}

void Vbo_Slots(struct RglVbo *x, MGLDispatchTable *t)
{
    x->table = t;
    x->task = FindTask(NULL);
    t->GLDrawRangeElements = Vbo_GLDrawRangeElements;
    t->GLVertexPointer = Vbo_GLVertexPointer;
    t->GLColorPointer = Vbo_GLColorPointer;
    t->GLNormalPointer = Vbo_GLNormalPointer;
    t->GLTexCoordPointer = Vbo_GLTexCoordPointer;
    core31_tab_used = 1;                /* rgltable.c asks V31_Want, and V31_Aim comes here */
    Rgltab_Arm(&x->r->core);
    Core_SetStateHook(Vbo_Sync);
    Rgltab_TableReset(x->r);
}

/* --- a context's --------------------------------------------------------------------------- */

struct RglVbo *Vbo_Make(struct Rgl *r, struct V31Ctx *v)
{
    struct RglVbo *x;

    x = (struct RglVbo *) AllocVec(sizeof(*x), MEMF_ANY | MEMF_CLEAR);
    if (x == NULL)
        return NULL;
    x->r = r;
    x->v = v;
    x->serial = 1;
    x->up.usage = GL_STATIC_DRAW;
    x->split_min = Core_SplitMin(&r->core);
    Forbid();
    x->next = vbo_list;
    vbo_list = x;
    Permit();
    r->vbo = x;
    return x;
}

void Vbo_Free(struct RglVbo *x)
{
    struct RglVbo **pp;
    struct RglVbo *o;
    struct V31Buf *b;
    MGLDispatchTable *t;
    ULONG i;
    BOOL other;

    t = x->table;
    other = FALSE;
    Forbid();
    for (pp = &vbo_list; *pp != NULL && *pp != x; pp = &(*pp)->next)
        ;
    if (*pp != NULL)
        *pp = x->next;
    for (o = vbo_list; o != NULL; o = o->next)
        if (o->table == t)
            other = TRUE;
    Permit();
    x->r->vbo = NULL;
    if (!other && t != NULL && Shell_TaskTable() == t)
        t->GLDrawRangeElements = MiniGLDispatchTable.GLDrawRangeElements;   /* (the rest: Rgltab_Free) */
    for (i = 0; i < VBO_HASH; i++)
        while ((b = x->hash[i]) != NULL)
        {
            x->hash[i] = b->next;
            Vbo_FreeBuf(x, b);
        }
    if (x->up.data != NULL)
        FreeVec(x->up.data);
    if (x->block != NULL)
        FreeVec(x->block);
    if (x->group != NULL)
        FreeVec(x->group);
    if (x->draw != NULL)
        FreeVec(x->draw);
    if (x->sets != NULL)
        FreeVec(x->sets);
    FreeVec(x);
}

/* --- the short way ------------------------------------------------------------------------ */

/* (these behind all that is not on it, and at this place: Vbo_Fill0) */
CORE_FILL(Vbo_Fill1, 2)

/* A draw in a lock, no group of the table's but a vertex program and a lock of more
 * vertices than Core_SplitMin (3171): what rgltable.c Vp_GLDrawElements and
 * Split_DrawElements do. A context without buffers has those in its slot;
 * from here Rgltab_DrawElementsNoEbo asks for all the groups again, for each draw,
 * and a mesh in 64 parts under the program's own lock and hints had 210
 * instructions and 140 lines of both caches more a part once a buffer had been
 * bound (GLBench geom.lay.plit.hint, 31 us, Hamiller) */
static VBO_COLD void InLock(struct Rgl *r, GLenum mode, GLsizei count, GLenum type, const GLvoid *list)
{
    struct Core *c;

    c = &r->core;
    if ((r->tab_hooks & GROUP_VP) == 0 || !VProg_Prepare(c))
    {
        if (r->split_lock)
            Core_DrawElementsSplit(c, &r->split, mode, (LONG) count, type, list);
        else
            Core_DrawElements(c, mode, (LONG) count, type, list);
    }
    if (c->error != 0)
        Noted(r, type);
}

/* array k is as in set s */
#define AS_SET(now, k) \
    ((now).ptr == s->a[k].ptr && (now).stride == s->a[k].stride && (now).type == s->a[k].type \
     && (now).size == s->a[k].size)

/* The arrays as they are set now, a VboSet: the one that was there for the same,
 * or a new one. NULL: one that is on is in no static buffer. x->draw is there */
static VBO_COLD struct VboSet *Set(struct RglVbo *x, const struct Core *c)
{
    struct VboSet *s;
    struct V31Buf *b;
    ULONG on, i, k, n, gen;

    on = c->va.enabled | (c->ca.enabled << 1) | (c->na.enabled << 2) | (c->ta[0].enabled << 3)
       | (c->ta[1].enabled << 4);
    if ((on & 1) == 0)
        return NULL;
    i = (ULONG) (unsigned long) c->va.ptr + on;
    PLACE(i, VBO_SET_BITS)
    for (n = 0; n < 4; n++)
    {
        s = &x->sets[i ^ n];
        if (s->on == on && AS_SET(c->va, 0) && ((on & 2) == 0 || AS_SET(c->ca, 1)) && ((on & 4) == 0 || AS_SET(c->na, 2))
            && ((on & 8) == 0 || AS_SET(c->ta[0], 3)) && ((on & 16) == 0 || AS_SET(c->ta[1], 4)))
            break;
    }
    if (n < 4 && s->changes == x->changes)
    {
        if (s != x->set)
        {
            if (x->set_draws != 0)
                Counted(x);
            x->set = s;
            s->used = ++x->set_used;
        }
        return s;
    }
    /* a buffer has changed since, or it is new: all of them static, and their bytes the same? */
    Settle(x);
    gen = 0;
    for (k = 0; k < VBO_ARRAYS; k++)
        if ((on >> k) & 1)
        {
            b = x->from[k].b;
            if (b == NULL || !b->st || x->from[k].room == 0)
                return NULL;
            if (b->gen > gen)
                gen = b->gen;
        }
    if (n == 4)
        for (k = 1, s = &x->sets[i]; k < 4; k++)
            if (x->set_used - x->sets[i ^ k].used > x->set_used - s->used)
                s = &x->sets[i ^ k];    /* the one longest not drawn from */
    if (n == 4 || s->gen != gen)
    {
        s->number = 0;
        s->twice = 0;
        s->on = on;
        s->gen = gen;
        for (k = 0; k < VBO_ARRAYS; k++)
            s->a[k] = *Arr(c, k);
    }
    s->changes = x->changes;
    for (k = 0, n = 0; k < VBO_ARRAYS; k++)
        if ((on >> k) & 1)
        {
            b = x->from[k].b;
            for (i = 0; i < n && s->buf[i] != b; i++)
                ;
            if (i == n)
                s->buf[n++] = b;
        }
    while (n < VBO_ARRAYS)
        s->buf[n++] = NULL;
    x->set = s;
    s->used = ++x->set_used;
    return s;
}

/* e's or o's block in the cache: u; goto gone if it is not there any more */
#define BLOCK(slot, k1, k2, gone) \
    q = c->uslot[(slot) & c->uslot_mask]; \
    if (q == 0) \
        goto gone; \
    u = &c->uq[q - 1]; \
    if (u->h1 != (k1) || u->h2 != (k2)) \
        goto gone;

/* ... it is drawn from */
#define DRAWN \
    u->epoch = c->epoch; \
    u->ref = 1; \
    c->stat_uc_hits++; \
    c->stat_uc_saved += u->ndw * 4;

/* o is this draw */
#define THIS(o) \
    ((o)->list == (const void *) list && (o)->count == (ULONG) count && ((o)->kind & 0xffffffUL) == kind \
     && (o)->color == color && (o)->set == s->number && (o)->gen == b->gen)

/* Two that need no key, for their vertices and their list are on the card: the next
 * part of a mesh (VBO_HELD), its list known (VboRange) and among the vertices
 * held; and a draw that comes again as it was the last time (VboDraw), the same
 * list of the same arrays under the same current values. So begins a mesh in
 * parts, and so go all the parts of one that have a colour each, are lit and not
 * lit in turn, or have a sphere map. What the core does for a draw in a lock
 * (array.c DrawLocked, DrawCached). The others: Alone */
static VBO_COLD void Part(GLcontext context, GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    struct Core *c;
    struct RglVbo *x;
    struct V31Buf *b;
    struct VboRange *e;
    struct VboDraw *o;
    struct VboSet *s;
    struct VboGroup *g;
    struct CoreUEntry *u;
    struct R2Aos aos;
    const UBYTE *list;
    ULONG units, hooks, q, kind, color, whole, prim, n;

    c = (struct Core *) context;
    x = ((struct Rgl *) context)->vbo;
    b = x->eb;
    hooks = ((struct Rgl *) context)->tab_hooks & GROUPS;
    if (c->wide_on || IN_BEGIN(c) || CORE_SCISSOR_EMPTY(c)
        || (hooks != 0 && (hooks != GROUP_VP || (c->lk_valid & VBO_HELD) == 0 || VProg_Prepare(c))))
        goto alone;                     /* (a program that is refused: once more, for the error) */
    units = Core_UnitsOn(c);
    CORE_ROOM(c, CORE_DRAW_DW);
    kind = units | (c->vnorm << 8);
    /* (a texture sent, or a frame that the room has cost: no vertices any more) */
    if ((c->lk_valid & VBO_HELD) != 0 && c->lk_units == kind && VALUES(c, units))
    {
        e = *b->link;
        if (e->off != (ULONG) indices || e->count != (ULONG) count || e->hold != x->hold || e->mode != mode)
        {
            if (b->range == NULL)
                goto alone;
            e = Entry(b, (ULONG) indices, (ULONG) count, type);
            if (e->stamp != b->writes || e->hold != x->hold || e->mode != mode)
                goto alone;
            *b->link = e;
        }
        BLOCK(e->slot, e->h1, e->h2, alone)
        DRAWN
        b->link = &e->next;
        x->hold_draws++;
        x->hold_pays += PAYS(e);
        q = c->heap.gpu + c->ucache_off + u->pos;
        whole = e->whole;
        prim = e->prim;
        n = x->hold_n;
        aos.comps = x->hold_vd;
        aos.gpu = c->lk_gpu;
    }
    else
    {
        if (hooks != 0 || x->draw == NULL || !c->ucache_on || c->no_ucache)
            goto alone;
        s = x->set;
        if ((c->lk_valid & VBO_SAME) == 0 && (s = Set(x, c)) == NULL)
            goto alone;
        list = b->data + (ULONG) indices;
        kind |= mode << 16;
        color = c->ca.enabled ? 0 : c->cur_color;
        DRAW_AT(q, list, count, kind, color, s->number)
        for (n = 0; o = &x->draw[q ^ n], !THIS(o); n++)
            if (n == 3)
                goto other;
        n = o->kind >> 24;
        if (n != 0
            && (((n & 1) != 0 && (o->st[0][0] != R2_FBITS(c->cur_st[0][0]) || o->st[0][1] != R2_FBITS(c->cur_st[0][1])))
                || ((n & 2) != 0
                    && (o->st[1][0] != R2_FBITS(c->cur_st[1][0]) || o->st[1][1] != R2_FBITS(c->cur_st[1][1])))))
            goto other;
        g = o->group;
        if (g != NULL && g->id != o->hold)
            goto other;                 /* the mesh has more vertices now, another block */
        aos.comps = o->vd;
        if (o->vd != 4 + c->x_vdw + (units & 1) * 2 + (units & 2))
            goto other;
        BLOCK(o->vslot, o->v1, o->v2, other)
        n = q;
        BLOCK(o->lslot, o->l1, o->l2, other)
        DRAWN
        q = c->heap.gpu + c->ucache_off + u->pos;
        u = &c->uq[n - 1];
        DRAWN
        aos.gpu = c->heap.gpu + c->ucache_off + u->pos;
        o->epoch = c->epoch;
        whole = o->whole;
        prim = o->prim;
        n = o->n;
        x->set_draws++;
        c->lk_valid = VBO_SAME;
        c->lk_gpu = aos.gpu;
        c->lk_units = kind & 0xffffUL;
        c->lk_color = c->cur_color;
        c->lk_st[0][0] = c->cur_st[0][0];
        c->lk_st[0][1] = c->cur_st[0][1];
        c->lk_st[1][0] = c->cur_st[1][0];
        c->lk_st[1][1] = c->cur_st[1][1];
        if (g != NULL)
        {
            /* the mesh's block: its other parts, too, are drawn from it */
            c->lk_valid = VBO_SAME | VBO_HELD;
            if (g->debt != 0)
                g->debt -= (g->debt < VBO_PAYS) ? g->debt : VBO_PAYS;
            x->hold_vd = o->vd;
            x->hold_most = o->most;
            if (x->hold_group != g || x->hold != o->hold || x->hold_set != s->number)
            {
                Settle(x);
                x->hold = o->hold;
                x->hold_group = g;
                x->hold_lo = g->lo;
                x->hold_hi = g->hi;
                x->hold_n = n;
                x->hold_gen = s->gen;
                x->hold_buf = s->buf;
                x->hold_set = s->number;
            }
        }
    }
    if (b->first == LISTED(c, (ULONG) indices))
        b->draws++;                     /* (Listed) */
    Core_Validate(c);
    Hw_VertexFormat(c, units);
    Core_MarkTextures(c, units);
    aos.stride = aos.comps;
    R2E_LoadVbpntr(c->cs, 1, &aos);
    R2E_DrawIndexed(c->cs, prim, whole, q, n);
    c->stat_lock_draws++;
    return;
alone:
    x->checked = 0;
    Alone(context, mode, count, type, indices);
    return;
other:
    x->checked = 1;
    Alone(context, mode, count, type, indices);
}

/* glDrawElements' slot while the task has buffers (rgltable.c AimArrays), in as
 * few steps as they can be for two: with nothing in a buffer, in the program's own
 * lock; and a list in a static buffer (Part). The others: Plain, Elements */
void V31_Ebo_GLDrawElements(GLcontext context, GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    struct Core *c;
    struct RglVbo *x;
    struct V31Buf *b;
    ULONG n;

    if (context == NULL)
        return;
    c = (struct Core *) context;
    x = ((struct Rgl *) context)->vbo;
    if (x == NULL || ((b = x->eb) == NULL && x->from[0].b == NULL))
    {
        if (c->lock_count != 0)
        {
            n = ((struct Rgl *) context)->tab_hooks & GROUPS;
            if (n == 0)
            {
                Core_DrawElements(c, mode, count, type, indices);
                if (c->error != 0)
                    Noted((struct Rgl *) context, type);
                return;
            }
            if ((n & ~(GROUP_VP | GROUP_SPLIT)) == 0)
            {
                InLock((struct Rgl *) context, mode, count, type, indices);
                return;
            }
        }
        Plain(context, mode, count, type, indices);
        return;
    }
    if (b != NULL && b->st && type == GL_UNSIGNED_SHORT && c->lock_count == 0)
    {
        n = x->many;
        x->many = c->lk_valid;
        if ((n | x->many) != 0)
            Part(context, mode, count, type, indices);
        else
        {
            /* pointers for each draw: nothing to gain from one more table */
            x->checked = 0;
            Alone(context, mode, count, type, indices);
        }
    }
    else
        Elements(context, mode, count, type, indices);
}

/* --- the pointers ------------------------------------------------------------------------- */

/* glVertexPointer and the others, from the first buffer bound on: what a program
 * calls in front of every draw. What came from where is rgl31.c's record
 * (V31_Pointer). It need not hear of a pointer into the same buffer again, or
 * into the program's memory again (same: NULL, base and end 0), in the format
 * the core has: that one is right, or the core would not have it */
#define POINTER(k, a, format) \
    if (context != NULL && (x = ((struct Rgl *) context)->vbo) != NULL) \
    { \
        f = &x->from[k]; \
        if (x->ab == f->same && (format) && (a).type == type && (a).stride == (ULONG) stride) \
        { \
            f->room = ((ULONG) p < f->end) ? f->end - (ULONG) p : 0; \
            (a).ptr = f->base + (ULONG) p; \
            c->lk_valid = 0; \
            return; \
        } \
    }

void Vbo_GLVertexPointer(GLcontext context, GLint size, GLenum type, GLsizei stride, const GLvoid *p)
{
    struct Core *c;
    struct RglVbo *x;
    struct VboFrom *f;

    c = (struct Core *) context;
    POINTER(0, c->va, c->va.size == (ULONG) size)
    V31_Pointer((struct Rgl *) context, 0, size, type, stride, p);
}

void Vbo_GLColorPointer(GLcontext context, GLint size, GLenum type, GLsizei stride, const GLvoid *p)
{
    struct Core *c;
    struct RglVbo *x;
    struct VboFrom *f;

    c = (struct Core *) context;
    POINTER(1, c->ca, c->ca.size == (ULONG) size)
    V31_Pointer((struct Rgl *) context, 1, size, type, stride, p);
}

void Vbo_GLNormalPointer(GLcontext context, GLenum type, GLsizei stride, const GLvoid *p)
{
    struct Core *c;
    struct RglVbo *x;
    struct VboFrom *f;

    c = (struct Core *) context;
    POINTER(2, c->na, c->na.size == 3)
    V31_Pointer((struct Rgl *) context, 2, 3, type, stride, p);
}

void Vbo_GLTexCoordPointer(GLcontext context, GLint size, GLenum type, GLsizei stride, const GLvoid *p)
{
    struct Core *c;
    struct RglVbo *x;
    struct VboFrom *f;
    struct CoreArray *a;

    if (context == NULL)
        return;
    c = (struct Core *) context;
    a = &c->ta[c->client_unit];
    POINTER(3 + c->client_unit, *a, a->size == (ULONG) size)
    V31_Pointer((struct Rgl *) context, 3 + c->client_unit, size, type, stride, p);
}
