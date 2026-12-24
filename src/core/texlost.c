/*
 * texlost.c -- textures whose texels went with the video memory they were in
 * (2026-12-24, RadeonGLNoMemory's texture heap; lib/cardmem.c).
 *
 * Without Picasso96's copy in fast RAM the texture heap can be thrown off a
 * full board. The library puts another one in its place, grey: the storage is
 * there again, what was in it only the program has. GL has a question for
 * that, glAreTexturesResident: a texture that lost texels is not resident
 * until they are loaded again.
 *
 * Per texture and level (and face of a cube map), so that a program that
 * loads its levels one by one is told GL_TRUE after the last one, not after
 * the first. What counts as loaded again:
 *   - an image of the level: glTexImage2D and 3D, glCompressedTexImage2D,
 *     glCopyTexImage2D, gluBuild2DMipmaps. With no pixels too: the program
 *     gives up what was there, and fills the parts it needs;
 *   - a sub-image, if it covers the whole level. A smaller one does not: the
 *     rest of the level is still grey, and the library cannot know whether
 *     the program is going to load it. Many small ones that cover the level
 *     together do not count either -- the marks are per level, not per texel;
 *   - glGenerateMipmapEXT for the levels it makes, if the first one is good.
 * Drawing into a texture (EXT_framebuffer_object) does not count.
 * A bitmap view (texview.c) is not in the heap: never lost.
 *
 * Nothing in here is called by a draw or a bind, and an upload pays one test
 * as long as nothing was lost. Linked behind everything (RGL31_LAST).
 */

#include "core.h"
#include "coreint.h"
#include "gl13.h"
#include "core31.h"
#include "texlost.h"

/* t's levels with texels, of one face */
static ULONG Have(const struct CoreTex *t, ULONG f)
{
    return t->cube ? t->face_lv[f] : (f == 0 ? t->levels : 0UL);
}

static ULONG IsLost(const struct CoreTex *t)
{
    return (ULONG) (t->lost[0] | t->lost[1] | t->lost[2] | t->lost[3] | t->lost[4] | t->lost[5]);
}

/* Every texture that holds texels in the heap loses them. Returns how many
 * of the program's own were good until now. */
static ULONG Mark(struct Core *c)
{
    struct CoreTex *t;
    ULONG i;
    ULONG f;
    ULONG n;
    ULONG old;

    n = 0;
    for (i = 0; i < CORE_MAX_TEX; i++)
    {
        t = c->tex[i];
        if (t == NULL || t->gpu == 0 || t->view != 0)
            continue;
        old = IsLost(t);
        for (f = 0; f < 6; f++)
            t->lost[f] |= (UWORD) Have(t, f);
        if (old == 0 && IsLost(t) != 0 && i != 0 && i < CORE_MAX_TEX - CORE_TEX_OWN)
            n++;
    }
    return n;
}

/* The heap is gone, and there is no other one yet: uploads go nowhere */
ULONG Core_TexGone(struct Core *c)
{
    if (c->tex_loss & 1)
        return 0;
    c->tex_loss |= 1;
    return Mark(c);
}

/* Another heap is in its place: what was loaded in between is lost as well */
ULONG Core_TexLose(struct Core *c)
{
    c->tex_loss = (c->tex_loss | 1) + 1;
    return Mark(c);
}

/* Around a call that loads texels: Begin, the call, End */
void Core_TexLoadBegin(struct Core *c, struct CoreTexLoad *s)
{
    s->loss = c->tex_loss;
    s->nowhere = c->stat_vram_lost;
    s->err = GL_NO_ERROR;
    if (s->loss != 0)
    {
        /* the call's own error, not one that waits for glGetError */
        s->err = c->error;
        c->error = GL_NO_ERROR;
    }
}

/* Did the call do its work, into the heap that is there now? several: it
 * uploads more than once, so a loss found on its way may have taken a part */
static ULONG Landed(struct Core *c, const struct CoreTexLoad *s, ULONG several)
{
    ULONG err;

    err = c->error;
    if (s->err != GL_NO_ERROR)
        c->error = s->err;              /* the first one stays */
    if ((c->tex_loss & 1) || c->stat_vram_lost != s->nowhere)
        return 0;
    if (c->tex_loss == s->loss)
        return (ULONG) (err == GL_NO_ERROR);
    /* the loss was found by this call's upload, so its arguments were good
     * (the error is the loss's own) */
    return (ULONG) !several;
}

/* The object a texture call's target names (texture.c, tex13.c); its face */
static struct CoreTex *Named(struct Core *c, ULONG target, ULONG *face)
{
    ULONG u;
    ULONG name;

    u = c->active_unit;
    *face = 0;
    if (target == GL_TEXTURE_2D)
        name = c->x_route ? c->bound_2d[u] : c->bound[u];
    else if (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z)
    {
        name = c->bound_cube[u];
        *face = target - GL_TEXTURE_CUBE_MAP_POSITIVE_X;
    }
    else if (target == GL_TEXTURE_3D)
        name = c->bound_3d[u];
    else
        return NULL;                    /* a proxy */
    return c->tex[name];
}

static ULONG Good(const struct CoreTex *t, ULONG was)
{
    return (ULONG) (was != 0 && IsLost(t) == 0 && t->name != 0
                    && t->name < CORE_MAX_TEX - CORE_TEX_OWN);
}

ULONG Core_TexLoadEnd(struct Core *c, const struct CoreTexLoad *s, ULONG target, ULONG levels,
                      ULONG several)
{
    struct CoreTex *t;
    ULONG f;
    ULONG was;
    ULONG have;

    if (c->tex_loss == 0)
        return 0;
    if (!Landed(c, s, several) || (t = Named(c, target, &f)) == NULL)
        return 0;
    was = IsLost(t);
    if (t->view != 0)
    {
        for (f = 0; f < 6; f++)
            t->lost[f] = 0;
        return Good(t, was);
    }
    have = Have(t, f);
    if (t->gpu == 0 || (have & levels) == 0)
        return 0;                       /* no room for it, or nothing stored */
    /* level 0 of another size drops the others: those are not missed */
    t->lost[f] &= (UWORD) (have & ~levels);
    return Good(t, was);
}

/* glGenerateMipmapEXT: the levels made from the first one are as good as it */
ULONG Core_TexMipsEnd(struct Core *c, const struct CoreTexLoad *s)
{
    struct CoreTex *t;
    ULONG f;

    if (c->tex_loss == 0)
        return 0;
    if (!Landed(c, s, 1) || (t = Named(c, GL_TEXTURE_2D, &f)) == NULL || t->gpu == 0)
        return 0;
    f = IsLost(t);
    t->lost[0] = (UWORD) ((t->lost[0] & 1) ? t->levels : 0UL);
    return Good(t, f);
}

/* Does a sub-image cover its whole level? (d: a 3D texture's slices) */
ULONG Core_TexWhole(struct Core *c, ULONG target, LONG level, LONG x, LONG y, LONG z, LONG w, LONG h, LONG d)
{
    struct CoreTex *t;
    ULONG f;
    ULONG lw;
    ULONG lh;
    ULONG ld;

    if (c->tex_loss == 0 || level < 0 || level >= CORE_MAX_LEVELS || x != 0 || y != 0 || z != 0
        || (t = Named(c, target, &f)) == NULL)
        return 0;
    lw = (t->w >> level) ? (t->w >> level) : 1;
    lh = (t->h >> level) ? (t->h >> level) : 1;
    ld = 1;
    if (target == GL_TEXTURE_3D)
    {
        ld = 1UL << t->vol_ld;          /* level 0 alone, its slices one above the other */
        lh = t->h >> t->vol_ld;
    }
    return (ULONG) (w == (LONG) lw && h == (LONG) lh && d == (LONG) ld);
}

/* glAreTexturesResident after its checks: 1 when every one is resident
 * (res left alone, GL 1.1 3.8.10), else 0 with each one's answer, 0 or 1, in
 * res: longwords, as MiniGL's GLboolean is an unsigned int */
ULONG Core_TexResident(struct Core *c, LONG n, const ULONG *names, ULONG *res)
{
    const struct CoreTex *t;
    ULONG all;
    ULONG pass;
    ULONG yes;
    LONG i;

    if (c->tex_loss == 0)
        return 1;
    all = 1;
    for (pass = 0; pass < 2; pass++)
    {
        for (i = 0; i < n; i++)
        {
            t = (names[i] < CORE_MAX_TEX) ? c->tex[names[i]] : NULL;
            yes = (ULONG) (t == NULL || t->view != 0
                           || (IsLost(t) == 0 && !((c->tex_loss & 1) && t->gpu != 0)));
            if (!yes)
                all = 0;
            if (pass != 0)
                res[i] = yes;
        }
        if (all || res == NULL)
            break;
    }
    return all;
}
