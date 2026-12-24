/*
 * texlost.h -- textures whose texels were lost with the texture heap, and
 * what counts as loading them again (texlost.c, 2026-12-24).
 */

#ifndef CORE_TEXLOST_H
#define CORE_TEXLOST_H

#include "core.h"

struct CoreTexLoad                      /* around one call that loads texels */
{
    ULONG loss;                         /* c->tex_loss, */
    ULONG nowhere;                      /* c->stat_vram_lost */
    ULONG err;                          /* and the waiting GL error before it */
};

/* the heap is gone; another one is there. Both return the program's textures
 * that were good until now and are not any more */
ULONG Core_TexGone(struct Core *c);
ULONG Core_TexLose(struct Core *c);

void  Core_TexLoadBegin(struct Core *c, struct CoreTexLoad *s);
/* levels: the mask of the levels the call loads whole (0: none); several: it
 * uploads more than once. 1 when that made a lost texture good again */
ULONG Core_TexLoadEnd(struct Core *c, const struct CoreTexLoad *s, ULONG target, ULONG levels,
                      ULONG several);
ULONG Core_TexMipsEnd(struct Core *c, const struct CoreTexLoad *s);
ULONG Core_TexWhole(struct Core *c, ULONG target, LONG level, LONG x, LONG y, LONG z, LONG w, LONG h,
                    LONG d);
ULONG Core_TexResident(struct Core *c, LONG n, const ULONG *names, ULONG *res);

#endif /* CORE_TEXLOST_H */
