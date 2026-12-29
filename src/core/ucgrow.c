/*
 * ucgrow.c -- the upload cache's size (2026-11-14, the rules and the grow
 * itself new 2026-12-29; docs/concept-dynamic-upload-cache.md, D1-D5
 * decided by the user).
 *
 * The cache (array.c) starts at CORE_UCACHE_BYTES. It is too small when it
 * sends bytes again that it had and dropped, or had to refuse: their keys
 * are kept as ghosts (array.c UPop, Core_UMissed), and a miss on a ghost is
 * a capacity miss. A miss on new data says nothing (GLQuake misses on new
 * data in every frame, at any size).
 *
 *   evidence  the bytes the capacity misses sent (ug_again), 1/UG_LEAK of
 *           them forgotten at each frame's end: more than 1/UG_SHARE of the
 *           cache's size is too much, from one bad frame or from many
 *           slightly bad ones. Or: no room beside what this frame has drawn
 *           (Core_UFull), and the program has promised that its arrays stay
 *           as they are (GL_RGL_static_arrays, nothing withdrawn since the
 *           last frame's end) -- they will be drawn again;
 *   grow    twice the size, but at most half of the free memory below the
 *           cache's block: as much as it takes stays free for textures. (D1
 *           wanted a free block of the new size, the old one kept beside it
 *           until then: the same limit where the size doubles.) Less than a
 *           quarter more is not worth it: refused;
 *   when    in the middle of the frame, at the first allocation after the
 *           evidence is there, or at the frame's end;
 *   shrink  a texture found no room: half, down to CORE_UCACHE_MIN, then
 *           off; RadeonGLUploadCache=0 (never used) off at once. The
 *           texture tries again after each step (texture.c, Core_TexAlloc).
 *           Until 2026-11-21 the floor was the start size (D2 (a)), and
 *           4 MB of a 16 MB heap never went to textures: Zod Engine's next
 *           map found no room and its floor stayed black (ZodEngine, 0 hits,
 *           584 allocations refused). A missing texture is a fault, a
 *           smaller cache only costs speed; one that is off stays off;
 *   calm    no grow for UG_CALM frames after a shrink or a refused grow;
 *   fixed   RadeonGLUploadCache=n: n MB, never resized (D4).
 *
 * Until 2026-12-29 a grow took 8 frames in a row with 64 capacity misses
 * (D5) and began with an empty cache. MEASURED, A4000D, GLBench's The
 * Valley (7 MB drawn in a frame, some of it twice): the first nine frames
 * took 1.1 to 3.1 seconds each, and with the ride at twice the speed the
 * bad frames came seven in a row at most and it never grew at all.
 *
 * Nothing moves in video RAM when the size changes. The cache's block is
 * the heap's last (Core_UCacheTop, as a context begins; textures come first
 * fit from the front) and grows and shrinks at its LOWER end. Every
 * entry keeps its GPU address, so what the GPU still draws from stays
 * valid and a grow needs no wait; only its position, counted from the
 * block's start, moves by the difference. The entries, their lookup table
 * and the ghosts are sized with the cache (one entry per CORE_UQ_BYTES,
 * four slots an entry) and made anew, and so is the staged mode's mirror
 * in fast RAM (D3: no room for it, no grow).
 *
 * Linked behind the hot code (Makefile CORE_LATE): array.c only calls in
 * on a miss.
 */

#include <stddef.h>

#include "core.h"
#include "coreint.h"

#define UG_SHARE    16          /* evidence: 1/16 of the size sent again */
#define UG_LEAK     16          /* ... 1/16 of it forgotten a frame */
#define UG_CALM     300         /* frames after a shrink or a refused grow */
#define UG_STEP     0x10000UL   /* a grow is a multiple of this */

/* ug_ghost, the last miss: a capacity miss whose bytes went into the
 * cache, or (refused) into the stream */
#define UG_KEPT     1
#define UG_REFUSED  2

struct UTabs
{
    struct CoreUEntry *uq;
    UWORD *uslot;
    ULONG *ughost;
    ULONG n;                    /* entries (a power of two) */
};

/* Entries for a cache of bytes: one per CORE_UQ_BYTES, a power of two */
static ULONG Entries(ULONG bytes)
{
    ULONG n;

    n = CORE_UQ_MAX;
    while (n > 256 && n * CORE_UQ_BYTES > bytes)
        n /= 2;
    return n;
}

/* Fast RAM that every reader writes before it reads (not cleared) */
static APTR Raw(struct Core *c, ULONG bytes)
{
    if (c->env.alloc_raw != NULL)
        return c->env.alloc_raw(c->env.env, bytes);
    return c->env.alloc(c->env.env, bytes);
}

static void TabsFree(struct Core *c, struct UTabs *t)
{
    if (t->uq != NULL)
        c->env.free(c->env.env, t->uq, t->n * sizeof(struct CoreUEntry));
    if (t->uslot != NULL)
        c->env.free(c->env.env, t->uslot, 4 * t->n * sizeof(UWORD));
    if (t->ughost != NULL)
        c->env.free(c->env.env, t->ughost, 2 * t->n * sizeof(ULONG));
    t->uq = NULL;
    t->uslot = NULL;
    t->ughost = NULL;
}

/* The slots and the ghosts are cleared by UCache_Clear or Slots, the
 * entries are written before they are read */
static ULONG TabsAlloc(struct Core *c, ULONG bytes, struct UTabs *t)
{
    t->n = Entries(bytes);
    t->uq = (struct CoreUEntry *) Raw(c, t->n * sizeof(struct CoreUEntry));
    t->uslot = (UWORD *) Raw(c, 4 * t->n * sizeof(UWORD));
    t->ughost = (ULONG *) Raw(c, 2 * t->n * sizeof(ULONG));
    if (t->uq != NULL && t->uslot != NULL && t->ughost != NULL)
        return 1;
    TabsFree(c, t);
    return 0;
}

static void TabsGet(struct Core *c, struct UTabs *t)
{
    t->uq = c->uq;
    t->uslot = c->uslot;
    t->ughost = c->ughost;
    t->n = c->uq_mask + 1;
}

static void TabsPut(struct Core *c, const struct UTabs *t)
{
    c->uq = t->uq;
    c->uslot = t->uslot;
    c->ughost = t->ughost;
    c->uq_mask = (t->uq != NULL) ? t->n - 1 : 0;
    c->uslot_mask = (t->uq != NULL) ? 4 * t->n - 1 : 0;
}

ULONG Core_UTables(struct Core *c, ULONG bytes)
{
    struct UTabs t;

    if (!TabsAlloc(c, bytes, &t))
        return 0;
    TabsPut(c, &t);
    UCache_Clear(c);
    return 1;
}

void Core_UTablesFree(struct Core *c)
{
    struct UTabs t;

    if (c->uq == NULL && c->uslot == NULL && c->ughost == NULL)
        return;
    TabsGet(c, &t);
    TabsFree(c, &t);
    TabsPut(c, &t);
}

/* The entries go into t's queue, from the k-th on, the first k after them;
 * t becomes the context's, the old tables are freed. Fewer places than
 * entries: the first ones stay behind. Slots comes after it. */
static void TabsMove(struct Core *c, const struct UTabs *t, ULONG k)
{
    struct UTabs old;
    ULONG i;
    ULONG n;

    n = c->uq_n;
    if (n > t->n)
    {
        k += n - t->n;
        n = t->n;
    }
    for (i = 0; i < n; i++, k++)
    {
        if (k >= c->uq_n)
            k -= c->uq_n;
        t->uq[i] = c->uq[(c->uq_head + k) & c->uq_mask];
    }
    TabsGet(c, &old);
    TabsFree(c, &old);
    TabsPut(c, t);
    c->uq_head = 0;
    c->uq_n = n;
}

/* The lookup table from the entries, each in the slot array.c's UInsert
 * would give it (the hash is USlot's, the 4 its UPROBE: ULook has to find
 * it). The ghosts empty: at this size nothing was dropped yet. */
static void Slots(struct Core *c)
{
    struct CoreUEntry *e;
    ULONG i, k, q, s, t, slot, age, best;

    for (i = 0; i <= c->uslot_mask; i++)
        c->uslot[i] = 0;
    for (i = 0; i < 2 * (c->uq_mask + 1); i++)
        c->ughost[i] = 0;
    for (i = 0; i < c->uq_n; i++)
    {
        q = (c->uq_head + i) & c->uq_mask;
        e = &c->uq[q];
        s = e->h1 ^ (e->h1 >> 11) ^ (e->h2 >> 17);
        slot = s & c->uslot_mask;
        best = 0;
        for (k = 0; k < 4; k++)
        {
            t = (s + k) & c->uslot_mask;
            if (c->uslot[t] == 0)
            {
                slot = t;
                break;
            }
            age = c->epoch - c->uq[c->uslot[t] - 1].epoch;
            if (age >= best)
            {
                best = age;
                slot = t;
            }
        }
        e->slot = slot;
        c->uslot[slot] = (UWORD) (q + 1);
    }
}

static void MirrorFree(struct Core *c)
{
    if (c->ushadow_mem != NULL)
        c->env.free(c->env.env, c->ushadow_mem, c->ucache_size + 16);
    c->ushadow_mem = NULL;
    c->ushadow = NULL;
}

static ULONG *Aligned16(APTR mem)
{
    return (ULONG *) ((UBYTE *) mem + ((16UL - ((ULONG) ((size_t) (const void *) mem & 15))) & 15UL));
}

/* n dwords, a multiple of 4 */
static void Copy(ULONG *d, const ULONG *s, ULONG n)
{
    for (; n != 0; n -= 4)
    {
        *d++ = *s++;
        *d++ = *s++;
        *d++ = *s++;
        *d++ = *s++;
    }
}

/* The cache's block in the heap's list; *end: where the one before it ends */
static struct CoreHeapBlock *Block(struct Core *c, ULONG *end)
{
    struct CoreHeapBlock *b;

    *end = 0;
    for (b = c->heap.blocks; b != NULL && b->offset != c->ucache_off; b = b->next)
        *end = b->offset + b->size;
    return b;
}

/* The bytes a grow may take (above), 0: too few */
static ULONG More(struct Core *c)
{
    ULONG end;
    ULONG more;

    if (Block(c, &end) == NULL)
        return 0;
    more = (c->ucache_off - end) / 2;
    if (more > c->ucache_size)
        more = c->ucache_size;
    more &= ~(UG_STEP - 1);
    return (more >= c->ucache_size / 4) ? more : 0;
}

/* The cache larger by more bytes, which the caller knows to be free below
 * its block; FALSE: no fast RAM, nothing has changed. The ring goes on in
 * the new part. */
static ULONG Grow(struct Core *c, ULONG more)
{
    struct UTabs t;
    struct CoreHeapBlock *b;
    APTR mem;
    ULONG i;
    ULONG k;

    b = Block(c, &i);
    if (b == NULL)
        return 0;
    mem = NULL;
    if (c->ustaged && (mem = Raw(c, c->ucache_size + more + 16)) == NULL)
        return 0;
    if (!TabsAlloc(c, c->ucache_size + more, &t))
    {
        if (mem != NULL)
            c->env.free(c->env.env, mem, c->ucache_size + more + 16);
        return 0;
    }
    if (mem != NULL)
    {
        Copy(Aligned16(mem) + more / 4, c->ushadow, c->ucache_size / 4);
        MirrorFree(c);
        c->ushadow_mem = mem;
        c->ushadow = Aligned16(mem);
    }
    b->offset -= more;
    b->size += more;
    c->heap.used += more;
    if (c->heap.used > c->heap.peak)
        c->heap.peak = c->heap.used;
    /* the queue runs in the ring's order from ucache_pos, from now on
     * position 0: what lies before the old ucache_pos comes first */
    for (k = 0; k < c->uq_n && c->uq[(c->uq_head + k) & c->uq_mask].pos >= c->ucache_pos; k++)
        ;
    TabsMove(c, &t, k);
    for (i = 0; i < c->uq_n; i++)
        c->uq[i].pos += more;
    c->ucache_pos = 0;
    c->ufull_epoch = 0;
    /* what waits for the flush's copy moves with the entries. The new part
     * must find a free range (array.c UDirty: none left and a position
     * before the last one's, and the flush copies all of the cache) */
    if (c->udirty_all)
    {
        c->udirty_all = 0;
        c->udirty_n = 1;
        c->udirty_off[0] = 0;
        c->udirty_len[0] = c->ucache_size;
    }
    if (c->udirty_n == CORE_UDIRTY)
    {
        /* the last two become one, with what is between them (the mirror
         * and video RAM hold the same there) */
        i = CORE_UDIRTY - 2;
        k = c->udirty_off[i] + c->udirty_len[i];
        if (c->udirty_off[i + 1] + c->udirty_len[i + 1] > k)
            k = c->udirty_off[i + 1] + c->udirty_len[i + 1];
        if (c->udirty_off[i + 1] < c->udirty_off[i])
            c->udirty_off[i] = c->udirty_off[i + 1];
        c->udirty_len[i] = k - c->udirty_off[i];
        c->udirty_n = CORE_UDIRTY - 1;
    }
    for (i = 0; i < c->udirty_n; i++)
        c->udirty_off[i] += more;
    c->ucache_off -= more;
    c->ucache_size += more;
    c->ucache_region += more;
    if (c->ucache_size > c->ucache_max)
        c->ucache_max = c->ucache_size;
    Slots(c);
    return 1;
}

/* The cache off for good, its video RAM, mirror and tables free. The GPU
 * must be idle. */
static void Off(struct Core *c)
{
    Heap_Free(c, c->ucache_off);
    MirrorFree(c);                  /* frees ucache_size + 16: before the size goes */
    Core_UTablesFree(c);
    c->uq_n = 0;
    c->ucache_on = 0;
    c->ucache_size = 0;
    c->ucache_region = 0;
    c->udirty_n = 0;
    c->udirty_all = 0;
}

/* The cache smaller by less bytes at its lower end; what lies above them
 * stays. The GPU must be idle. */
static void Less(struct Core *c, ULONG less)
{
    struct UTabs t;
    struct CoreHeapBlock *b;
    struct CoreUEntry *e;
    APTR mem;
    ULONG bytes;
    ULONG end;
    ULONG i;
    ULONG n;

    bytes = c->ucache_size - less;
    b = Block(c, &end);
    if (b == NULL)
    {
        Off(c);
        return;
    }
    if (c->ustaged)
    {
        /* the mirror smaller too; no fast RAM for both at a time: empty */
        mem = Raw(c, bytes + 16);
        if (mem != NULL)
        {
            Copy(Aligned16(mem), c->ushadow + less / 4, bytes / 4);
            MirrorFree(c);
        }
        else
        {
            MirrorFree(c);
            mem = Raw(c, bytes + 16);
            if (mem == NULL)
            {
                Off(c);
                return;
            }
            c->uq_n = 0;
            c->udirty_n = 0;
            c->udirty_all = 0;
        }
        c->ushadow_mem = mem;
        c->ushadow = Aligned16(mem);
    }
    b->offset += less;
    b->size -= less;
    c->heap.used -= less;
    c->ucache_off += less;
    c->ucache_size = bytes;
    c->ucache_region -= less;
    c->ucache_pos = (c->ucache_pos > less) ? c->ucache_pos - less : 0;
    c->ufull_epoch = 0;
    /* the entries that stay, in their order */
    n = 0;
    for (i = 0; i < c->uq_n; i++)
    {
        e = &c->uq[(c->uq_head + i) & c->uq_mask];
        if (e->pos < less)
            continue;
        e->pos -= less;
        c->uq[(c->uq_head + n) & c->uq_mask] = *e;
        n++;
    }
    c->uq_n = n;
    n = 0;
    for (i = 0; i < c->udirty_n; i++)
    {
        end = c->udirty_off[i] + c->udirty_len[i];
        if (end <= less)
            continue;
        c->udirty_off[n] = (c->udirty_off[i] > less) ? c->udirty_off[i] - less : 0;
        c->udirty_len[n] = end - less - c->udirty_off[n];
        n++;
    }
    c->udirty_n = n;
    /* smaller tables, if there is fast RAM for them; the old ones do too */
    if (Entries(bytes) <= c->uq_mask && TabsAlloc(c, bytes, &t))
        TabsMove(c, &t, 0);
    Slots(c);
}

/* full: Core_UFull asks, there is no room beside what this frame drew */
ULONG Core_UGrow(struct Core *c, ULONG full)
{
    ULONG more;

    if (c->ug_calm != 0 || c->ucache_fixed || c->no_ucache || !c->ucache_on || c->ucache_size == 0
        || c->ug_busy == c->epoch)
        return 0;
    if (c->ug_again < c->ucache_size / UG_SHARE
        && !(full && c->static_arrays && c->static_gen == c->ug_gen))
        return 0;
    more = More(c);
    if (more != 0 && Grow(c, more))
    {
        c->stat_uc_grows++;
        c->ug_again = 0;
        return 1;
    }
    if (more == 0)
        c->heap.fails++;            /* (rglread.c VramRefused takes it off again) */
    c->ug_why = (more == 0) ? UG_HEAP : UG_FASTRAM;
    c->stat_uc_refused++;
    c->ug_calm = UG_CALM;
    return 0;
}

/* A missed key the cache had dropped or refused: a capacity miss. Refused
 * now, it becomes a ghost itself (missed again, it counts). */
static void Ghost(struct Core *c, const ULONG *h, ULONG refused)
{
    ULONG *g;

    if (h == NULL)
        return;
    g = c->ughost + 2 * ((h[0] ^ (h[1] >> 9)) & c->uq_mask);
    if (g[0] == h[0] && g[1] == h[1])
    {
        c->stat_uc_cap++;
        g[0] = 0;
        g[1] = 0;
    }
    if (refused)
    {
        g[0] = h[0];
        g[1] = h[1];
    }
}

/* What the last miss sent, known only now, if it was a capacity miss */
static void Settle(struct Core *c)
{
    ULONG n;

    if (c->ug_ghost == 0)
        return;
    if (c->ug_ghost == UG_KEPT)
        n = c->stat_uc_written - c->ug_wrote;
    else
        n = c->stat_stream_bytes - c->ug_sent;
    c->ug_ghost = 0;
    c->ug_again += n;
    c->stat_uc_again += n;
}

/* Called between UAlloc and UInsert: the room it found is a position in the
 * block as it is, so nothing may be moved here. With the evidence there,
 * every entry is marked as drawn in this epoch instead: the next allocation
 * finds no room and comes to Core_UFull, where the cache can grow -- before
 * the new block's allocations drop, one after the other, what the rest of
 * the frame is about to draw. */
void Core_UMissed(struct Core *c, const ULONG *vh, const ULONG *ih, ULONG refused)
{
    ULONG cap;
    ULONG i;

    Settle(c);
    c->ug_wrote = c->stat_uc_written;
    c->ug_sent = c->stat_stream_bytes;
    cap = c->stat_uc_cap;
    Ghost(c, vh, refused);
    Ghost(c, ih, refused);
    if (c->stat_uc_cap != cap)
        c->ug_ghost = refused ? UG_REFUSED : UG_KEPT;
    if (c->ug_again < c->ucache_size / UG_SHARE || c->ug_calm != 0 || c->ucache_fixed
        || c->ug_pin == c->epoch || c->ug_busy == c->epoch)
        return;
    if (More(c) == 0)
    {
        (void) Core_UGrow(c, 0);        /* refused: counted, and calm */
        return;
    }
    c->ug_pin = c->epoch;
    for (i = 0; i < c->uq_n; i++)
        c->uq[(c->uq_head + i) & c->uq_mask].epoch = c->epoch;
}

/* The end of every frame: 14 instructions on the 68060 if no capacity miss is
 * left to think about (27 until 2026-12-29) */
void Core_UCacheFrame(struct Core *c)
{
    if (c->ug_calm != 0)
        c->ug_calm--;
    c->ug_gen = c->static_gen;
    if ((c->ug_again | c->ug_ghost) == 0)
        return;
    Settle(c);
    (void) Core_UGrow(c, 0);
    c->ug_again -= (c->ug_again + UG_LEAK - 1) / UG_LEAK;
}

ULONG Core_UCacheShrink(struct Core *c)
{
    ULONG want;

    c->ug_calm = UG_CALM;           /* a texture found no room: no grow for a while */
    c->ug_again = 0;
    if (!c->ucache_on || c->ucache_fixed || c->ucache_size == 0)
        return 0;
    want = (c->ucache_size / 2) & ~31UL;
    if (c->no_ucache || c->ucache_size <= CORE_UCACHE_MIN)
        want = 0;
    else if (want < CORE_UCACHE_MIN)
        want = CORE_UCACHE_MIN;
    if (c->env.wait_idle != NULL)
        c->env.wait_idle(c->env.env);
    c->stat_idle_waits++;
    Core_GpuIdle(c);
    if (want == 0)
        Off(c);
    else
        Less(c, c->ucache_size - want);
    c->stat_uc_shrinks++;
    return 1;
}

/* Heap_Alloc for a texture (or a program's depth buffer): the cache gives
 * way until there is room */
ULONG Core_TexAlloc(struct Core *c, ULONG bytes, ULONG align)
{
    ULONG off;

    do
        off = Heap_Alloc(c, bytes, align);
    while (off == 0xffffffffUL && Core_UCacheShrink(c));
    return off;
}

/* As a context begins, before anything is drawn or loaded: the cache's
 * block, which Core_Init put behind the stream, to the heap's end. (Memory
 * the mirror did not allow, Core_SetVram, goes back to the heap.) */
void Core_UCacheTop(struct Core *c)
{
    struct CoreHeapBlock **pp;
    struct CoreHeapBlock **own;
    struct CoreHeapBlock *b;
    ULONG end;
    ULONG off;

    if (c->ucache_size == 0 || c->uq_n != 0)
        return;
    own = NULL;
    end = 0;
    for (pp = &c->heap.blocks; *pp != NULL; pp = &(*pp)->next)
    {
        if ((*pp)->offset == c->ucache_off)
            own = pp;
        else
            end = (*pp)->offset + (*pp)->size;
    }
    off = ((c->heap.gpu + c->heap.size - c->ucache_size) & ~31UL) - c->heap.gpu;
    if (own == NULL || off < end)
        return;
    b = *own;
    if (b->next != NULL)
    {
        *own = b->next;             /* pp: the last block's next */
        *pp = b;
        b->next = NULL;
    }
    c->heap.used -= b->size - c->ucache_size;
    b->offset = off;
    b->size = c->ucache_size;
    c->ucache_off = off;
    c->ucache_region = c->ucache_size;
}

void Core_UCacheFix(struct Core *c, ULONG bytes)
{
    ULONG end;

    bytes &= ~31UL;
    if (!c->ucache_on || c->ucache_size == 0 || bytes == 0)
        return;
    Core_UCacheTop(c);
    if (bytes < c->ucache_size)
        Less(c, c->ucache_size - bytes);
    else if (bytes > c->ucache_size && Block(c, &end) != NULL
             && c->ucache_off - end >= bytes - c->ucache_size)
        (void) Grow(c, bytes - c->ucache_size);     /* refused: the size stays */
    c->ucache_fixed = 1;
    c->ucache_start = c->ucache_size;
    /* the start's 4 MB, given back before the program drew or loaded
     * anything, is not the cache's largest nor the heap's peak (Reflector,
     * 2026-11-14: "largest 4096" and a 4.5 MB peak with =2) */
    c->ucache_max = c->ucache_size;
    c->heap.peak = c->heap.used;
}

/* The vertex program path behind this module (tools/hot_layout.py's second
 * list) in the cache sets it had */
CORE_FILL(UcGrow_Fill0, 166)
