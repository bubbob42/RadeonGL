/*
 * rglss.c -- supersampling, the library's side (2026-11-30;
 * docs/concept-supersample-2026-11.md, decided by the user: 2 x 2 and
 * 1 x 2, switched by RadeonGLSupersample alone, own screens first, no room
 * on the card = off with a log line, its own release).
 *
 *   SetEnv RadeonGLSupersample 2x2     (or 1x2; 0 or unset: off)
 *
 * read when an own-screen context opens (a program's own local variable
 * works too). The back buffer is then made twice as wide and tall (2x2) or
 * twice as tall (1x2) as the screen: CardFlip_Open's wrapper below runs in
 * card.c's OpenGLScreen after the screen's size is set and before the back
 * buffer is allocated, so card.c allocates, locks and follows the big one
 * as it does any back buffer. Everything is drawn at that size; the
 * present filters it down (src/core/ssaa.c).
 *
 * Triple buffering goes with it (2026-12-28; card.h CARD_FLIP_RESOLVE): the
 * present filters into the hidden third of the tall GL screen and the display
 * is panned onto it, no tear and no wait for the beam as in the copy with
 * vertical sync. With RadeonGLFlip=csb and csbnowait too (2026-12-30): there
 * the hidden one is a screen buffer with an address of its own, and
 * ChangeScreenBuffer shows it, by the same rules as without supersampling
 * (cardflip.c). The three ways, a third standing for a screen buffer too:
 *
 *   k->flip_on  target           the present              asked for
 *   direct      the third        nothing to copy          three buffers
 *   resolve     its own, doubled filters into the third   ... supersampled
 *   0           its own          copies (supersampled:    two buffers, or the
 *                                filters) onto the screen  three not to be had
 *
 * What the program sets in pixels is doubled on its way in (viewport,
 * scissor, and with 2x2 line width and point size) and halved again in
 * glGet; glReadPixels, the copies into textures and mglWriteShotPPM read the
 * doubled area and average it. A framebuffer object is not doubled: nothing
 * of this while one is bound (2026-12-27). The factors of now are Ss_Units';
 * rgl31.c and core31.c ask for them where they speak window pixels (raster
 * position, pixel rectangles, stipple, accumulation buffer).
 *
 * Every function here wraps one of the same name that was renamed where it
 * lives (frame.c, cardflip.c, rgl.c, rgllight.c, rglcompat.c, rglread.c,
 * rglglut.c, cardview.c: names alone, those objects keep their bytes), and the file
 * is linked LAST (Makefile LIB_LAST): GLQuake's code stays where 0.24 has
 * it. Without supersampling each wrapper costs one test.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/var.h>
#include <graphics/gfx.h>
#include <intuition/intuition.h>
#include <libraries/Picasso96.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/Picasso96.h>
#include <libraries/minigl_dispatch.h>

#include "rgl_dispatch.h"
#include "backend.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "sprite.h"
#include "r2ring.h"
#include "nullcard.h"
#include "card.h"
#include "cardflip.h"
#include "rglint.h"
#include "rglglut.h"
#include <mgl/glut.h>

extern struct Library *P96Base;

#define SS_LIMIT    2048            /* the R200's largest target and texture side */
#define SS_HEAP     (17UL << 20)    /* left on the board for the heap (16 MB) and more */
#define SS_NOTES    4

/* --- what was asked and what came of it, for the log ------------------------------------ */

struct SsNote
{
    struct Card *k;
    ULONG asked_x, asked_y;         /* RadeonGLSupersample */
    ULONG rx, ry;                   /* what the back buffer got */
    ULONG screen_w, screen_h;
    const char *why;                /* off: the reason; or what changed */
};

static struct SsNote ss_note[SS_NOTES];

/* card k's note, or NULL */
static struct SsNote *Noted(const struct Card *k)
{
    ULONG i;

    for (i = 0; i < SS_NOTES; i++)
        if (ss_note[i].k == k)
            return &ss_note[i];
    return NULL;
}

static struct SsNote *Note(struct Card *k)
{
    struct SsNote *n;
    ULONG i;

    n = Noted(k);
    if (n != NULL)
        return n;
    for (i = 0; i < SS_NOTES; i++)
        if (ss_note[i].k == NULL)
            break;
    if (i == SS_NOTES)
        i = 0;                      /* more own screens than notes: the oldest goes */
    ss_note[i].k = k;
    return &ss_note[i];
}

static void Append(char *d, ULONG max, const char *s)
{
    ULONG n;

    for (n = 0; n < max - 1 && d[n] != 0; n++)
        ;
    while (n < max - 1 && *s != 0)
        d[n++] = *s++;
    d[n] = 0;
}

/* RadeonGLSupersample: "2x2" (also "4") or "1x2"; anything else is off */
static void Want(ULONG *rx, ULONG *ry)
{
    char v[16];
    LONG n;

    *rx = 1;
    *ry = 1;
    n = GetVar((STRPTR) "RadeonGLSupersample", (STRPTR) v, sizeof(v), 0);
    if (n <= 0)
        return;
    if ((v[0] == '2' && (v[1] == 'x' || v[1] == 'X') && v[2] == '2') || (v[0] == '4' && v[1] == 0))
    {
        *rx = 2;
        *ry = 2;
    }
    else if (v[0] == '1' && (v[1] == 'x' || v[1] == 'X') && v[2] == '2')
        *ry = 2;
}

/* The back buffer at rx x ry (colour, then Z16 in whole 64 x 16 tiles, as
 * card.c AllocTarget) and the heap's 16 MB on top: the board's largest free
 * block must hold them, or supersampling stays off */
static BOOL Room(struct Card *k, ULONG rx, ULONG ry)
{
    struct TagItem t[2];
    ULONG largest;
    ULONG w;
    ULONG h;
    ULONG need;

    w = k->width * rx;
    h = k->height * ry;
    need = ((w + 15) & ~15UL) * h * k->bpp + 4096
         + ((w + 63) & ~63UL) * ((h + 15) & ~15UL) * 2 + 8192;
    largest = 0;
    t[0].ti_Tag = P96BD_LargestFreeMemory;
    t[0].ti_Data = (ULONG) &largest;
    t[1].ti_Tag = TAG_DONE;
    t[1].ti_Data = 0;
    (void) p96GetBoardDataTagList(k->board, t);
    return (BOOL) (largest >= need + SS_HEAP);
}

/* card.c's OpenGLScreen, after the screen's size is set: the back buffer's
 * size, before AllocTarget, and triple buffering. Only a fresh screen (no
 * back buffer yet): the call in CloseGLScreen's failure path reopens
 * ChangeScreenBuffer's buffers as they were, whatever RadeonGLSupersample
 * says by now -- its back buffer is still the old one, and so are its rows
 * and, doubled, the present that filters it. */
void CardFlip_Open(struct Card *k)
{
    struct SsNote *n;
    ULONG rx;
    ULONG ry;
    ULONG pitch;

    if (k->b[CARD_TARGET].bm != NULL || k->flip_on || k->width != k->show_w || k->height != k->show_h)
    {
        pitch = k->pitch;
        CardFlip_OpenBase(k);
        if (k->width != k->show_w || k->height != k->show_h)
        {
            k->pitch = pitch;
            if (k->flip_on)
                k->flip_on = CARD_FLIP_RESOLVE;
        }
        return;
    }
    Want(&rx, &ry);
    n = Note(k);
    n->asked_x = rx;
    n->asked_y = ry;
    n->rx = 1;
    n->ry = 1;
    n->screen_w = k->width;
    n->screen_h = k->height;
    n->why = NULL;
    if (rx * ry > 1)
    {
        if (rx == 2 && k->width * 2 > SS_LIMIT && k->height * ry <= SS_LIMIT)
        {
            rx = 1;                 /* 2x2 wider than the Radeon draws: 1x2 */
            n->why = "2x2 would be wider than 2048 pixels: 1x2";
        }
        if (k->width * rx > SS_LIMIT || k->height * ry > SS_LIMIT)
        {
            n->why = "off: the doubled size would be beyond the Radeon's 2048 pixels";
            rx = ry = 1;
        }
    }
    /* the thirds or the screen buffers, while k->width and height are the
     * screen's still, and before the room is measured: Intuition's two more
     * buffers come out of the same memory. If they are there, the present
     * filters into one, else (two buffers, no tall screen, no ScreenBuffers)
     * onto the screen */
    CardFlip_OpenBase(k);
    if (rx * ry > 1 && !Room(k, rx, ry))
    {
        n->why = "off: not enough room on the card (the back buffer and a 16 MB texture heap)";
        rx = ry = 1;
    }
    if (rx * ry == 1)
        return;                     /* (three buffers stay, drawn into straight) */
    if (k->flip_on)
        k->flip_on = CARD_FLIP_RESOLVE;
    k->width *= rx;
    k->height *= ry;
    n->rx = rx;
    n->ry = ry;
}

/* Asked where the size wished for is the target's already (rgl.c's and
 * card.c's resize): nothing to do unless the screen would come out another.
 * A supersampled one is half of its target or less: up to 0.76 a resize from
 * 640 x 480 to 1280 x 960 under 2 x 2 answered GL_TRUE and changed nothing.
 * Another RadeonGLSupersample than at the open counts too (up to 0.77 only
 * another buffering did, so switching it on needed one); one that was
 * refused (no room) is the same wish and does not reopen the screen. */
BOOL CardFlip_Changed(struct Card *k)
{
    const struct SsNote *n;
    ULONG rx;
    ULONG ry;

    if (k->width == 2 * k->show_w || k->height == 2 * k->show_h)
        return TRUE;
    if (CardFlip_ChangedBase(k))
        return TRUE;
    n = Noted(k);
    if (n == NULL)
        return FALSE;
    Want(&rx, &ry);
    return (BOOL) (rx != n->asked_x || ry != n->asked_y);
}

/* --- supersampling with triple buffering ---------------------------------------------------- */

/* The end of a frame (rgl.c: one flush, with the present). Supersampled,
 * only that flush draws into the hidden third (or screen buffer), so only it
 * may wait for the third to leave the display; CardFlip_Safe hears of it here
 * (card.c's hot CardFlush keeps its bytes) */
void Rgl_SwitchDisplay(GLcontext context)
{
    struct Rgl *r;

    r = (struct Rgl *) context;
    if (r == NULL || !r->real || r->rad.flip == NULL)
    {
        Rgl_SwitchDisplayBase(context);
        return;
    }
    r->rad.flip->swap = 1;
    Rgl_SwitchDisplayBase(context);
    r->rad.flip->swap = 0;
}

/* glFinish (rgl.c: a flush, the Radeon idle). With three buffers it puts the
 * frame presented last on show, too (cardflip.c), with no other card's frame in
 * between -- not inside glBegin, an error that does nothing, nor while the
 * program holds mglLockBack's Picasso96 lock */
void Hook_GLFinish(GLcontext context)
{
    struct Rgl *r;

    r = (struct Rgl *) context;
    if (r == NULL || r->rad.flip_on == 0 || r->lb_lock != 0 || IN_BEGIN(&r->core))
    {
        RglHook_GLFinish(context);
        return;
    }
    Card_Obtain();
    RglHook_GLFinish(context);
    CardFlip_Finish(&r->rad);
    Card_Release();
}

/* The doubled back buffer filtered down (Core_Present: ssaa.c) into the
 * third sm.draw, which neither is on the display nor waits to be. In one
 * piece: nobody shows the third yet, so there is no beam to stay ahead of,
 * vertical sync or not. The screen's address in b[CARD_SCREEN] becomes the
 * third's until the next lock: what the present writes to, and so what
 * CardFlush lets the checker accept -- this third and no other.
 * ChangeScreenBuffer's sm.draw is a bitmap of its own, the one the flush
 * locked as b[CARD_SCREEN], and panel is 0. FALSE: nothing drawn. */
static BOOL Resolve(struct Card *k)
{
    struct CoreScreen s;
    struct CardFlip *f;
    struct CardBm *b;
    const ULONG *from;
    ULONG sync;

    f = k->flip;
    b = &k->b[CARD_SCREEN];
    s.gpu = b->gpu + f->sm.draw * f->panel;
    s.pitch = b->bpr / k->bpp;
    s.format = k->show_format;
    s.width = k->show_w;
    s.height = k->show_h;
    if ((s.gpu & 15) != 0 || s.pitch % 8 != 0 || b->bpr != f->rows || CardFlip_Held(k))
    {
        k->noscreen++;              /* as card.c's copy */
        k->presents--;              /* (it counts this one) */
        return FALSE;
    }
    b->gpu = s.gpu;
    k->cs.end = k->cmd + CARD_CMD_DW;   /* the reserve */
    from = k->cs.ptr;
    sync = k->core->sync;
    k->core->sync = 0;
    Core_Present(k->core, &s, 0, 0);
    k->core->sync = sync;
    if (k->cs.ptr == from)
        return FALSE;
    f->resolves++;
    return TRUE;
}

/* A frame's end in the lock (card.c). Supersampled its picture goes into
 * the third first; nothing drawn (glBegin still open, an address the Radeon
 * cannot draw to, a screen buffer the display has) is nothing to show: the
 * bookkeeping stays as it is, and the next present goes into the same third */
void CardFlip_Present(struct Card *k)
{
    if (CARD_RESOLVE(k) && !Resolve(k))
    {
        k->flip->presented = 0;
        return;
    }
    CardFlip_PresentBase(k);
}

/* The back buffer's factors over the screen: 1 x 1 without supersampling */
static void Factors(const struct Rgl *r, ULONG *rx, ULONG *ry)
{
    const struct Card *k;

    *rx = 1;
    *ry = 1;
    if (r == NULL || !r->real)
        return;
    k = &r->rad;
    if (k->kind != CARD_KIND_SCREEN || k->show_w == 0 || k->show_h == 0)
        return;
    if (k->width == 2 * k->show_w)
        *rx = 2;
    if (k->height == 2 * k->show_h)
        *ry = 2;
}

/* --- the window's size ----------------------------------------------------------------------- */

/* The context's window or screen in the program's pixels. glutGet and
 * glutGameModeGet gave the target's until 0.76: twice the screen's, and a
 * framebuffer object's while one was bound. */
static int ShowSize(const struct Rgl *r, ULONG high)
{
    ULONG rx;
    ULONG ry;

    if (r == NULL)
        return 0;
    if (!r->real)                   /* the null card has no buffer of its own */
        return (int) (high ? r->core.target.height : r->core.target.width);
    Factors(r, &rx, &ry);
    return (int) (high ? r->rad.height / ry : r->rad.width / rx);
}

int Hook_GLUTGet(GLenum state)
{
    struct Glut *g;

    if (state != GLUT_WINDOW_WIDTH && state != GLUT_WINDOW_HEIGHT)
        return RglHook_GLUTGet(state);
    if ((g = Rglg_Me()) == NULL)
        return -1;
    return ShowSize((struct Rgl *) g->ctx, (ULONG) (state == GLUT_WINDOW_HEIGHT));
}

int Hook_GLUTGameModeGet(GLenum query)
{
    struct Glut *g;

    if ((query == GLUT_GAME_MODE_WIDTH || query == GLUT_GAME_MODE_HEIGHT) && (g = Rglg_Me()) != NULL
        && g->game && g->ctx != NULL)
        return ShowSize((struct Rgl *) g->ctx, (ULONG) (query == GLUT_GAME_MODE_HEIGHT));
    return RglHook_GLUTGameModeGet(query);
}

/* --- the log ----------------------------------------------------------------------------- */

static void PutU(struct LogOut *f, ULONG v)
{
    char b[12];
    ULONG i;

    i = sizeof(b) - 1;
    b[i] = 0;
    do
    {
        b[--i] = (char) ('0' + v % 10);
        v /= 10;
    } while (v != 0 && i > 0);
    Rgl_LogPut(f, b + i);
}

void CardFlip_Log(struct LogOut *f, struct Card *k)
{
    struct SsNote *n;

    n = Noted(k);
    if (n != NULL && n->asked_x * n->asked_y > 1)
    {
        Rgl_LogPut(f, "supersampling (RadeonGLSupersample): ");
        if (n->rx * n->ry > 1)
        {
            PutU(f, n->rx); Rgl_LogPut(f, "x"); PutU(f, n->ry);
            Rgl_LogPut(f, ", drawn at "); PutU(f, n->screen_w * n->rx);
            Rgl_LogPut(f, " x "); PutU(f, n->screen_h * n->ry);
            Rgl_LogPut(f, " for the screen's "); PutU(f, n->screen_w);
            Rgl_LogPut(f, " x "); PutU(f, n->screen_h);
            Rgl_LogPut(f, ", filtered at the present");
            if (n->why != NULL)
            {
                Rgl_LogPut(f, " (");
                Rgl_LogPut(f, n->why);
                Rgl_LogPut(f, ")");
            }
            if (CARD_RESOLVE(k))
            {
                Rgl_LogPut(f, k->flip->mode == CARD_FLIP_CSB
                              ? " into the triple buffering's hidden screen buffer ("
                              : " into the hidden third of the triple buffering's screen (");
                PutU(f, k->flip->resolves);
                Rgl_LogPut(f, " times)");
            }
        }
        else
            Rgl_LogPut(f, n->why != NULL ? n->why : "off");
        Rgl_LogPut(f, "\n");
    }
    CardFlip_LogBase(f, k);
}

/* --- what the program sets in pixels ------------------------------------------------------- */

void Ss_Window(struct Core *c, ULONG *rx, ULONG *ry)
{
    Factors((struct Rgl *) c, rx, ry);
}

/* The factors of the target drawn into now: 1 x 1 in a framebuffer object,
 * whose pixels are the program's own (core31.c FboUnits converts what is set
 * already when one is bound or left) */
void Ss_Units(GLcontext context, ULONG *rx, ULONG *ry)
{
    Factors((struct Rgl *) context, rx, ry);
    if (*rx * *ry > 1 && Core31_FboBound((struct Core *) context) != 0)
    {
        *rx = 1;
        *ry = 1;
    }
}

void Hook_GLViewport(GLcontext context, GLint x, GLint y, GLsizei width, GLsizei height)
{
    ULONG rx;
    ULONG ry;

    Ss_Units(context, &rx, &ry);
    RglHook_GLViewport(context, x * (GLint) rx, y * (GLint) ry, width * (GLsizei) rx, height * (GLsizei) ry);
}

void Hook_GLScissor(GLcontext context, GLint x, GLint y, GLsizei width, GLsizei height)
{
    ULONG rx;
    ULONG ry;

    Ss_Units(context, &rx, &ry);
    RglHook_GLScissor(context, x * (GLint) rx, y * (GLint) ry, width * (GLsizei) rx, height * (GLsizei) ry);
}

/* The new screen may be supersampled another way than the old one: switched
 * by RadeonGLSupersample in between, or with no room at the new size. What
 * the program had set follows (GL: a new size changes no state) -- up to 0.76
 * it kept the old factors: glGet(GL_LINE_WIDTH) 0.5 where it had set 1, and
 * the viewport half or twice its own. In a framebuffer object it is in the
 * object's pixels, and the unbind takes the new factors. */
GLboolean Rgl_ResizeContext(GLcontext context, GLsizei width, GLsizei height)
{
    struct Rgl *r;
    ULONG ox;
    ULONG oy;
    ULONG nx;
    ULONG ny;
    GLboolean ok;

    r = (struct Rgl *) context;
    Factors(r, &ox, &oy);
    ok = Rgl_ResizeContextBase(context, width, height);
    Factors(r, &nx, &ny);
    if (ox != nx || oy != ny)
    {
        if (Core31_FboBound(&r->core) == 0)
            Core31_Rescale(&r->core, ox, oy, nx, ny);
        if (Core31_Sprite(&r->core, 0) != NULL && sprite_tell != NULL)
            sprite_tell(&r->core);          /* a vertex program's sizes: doubled now, or no more */
    }
    return ok;
}

/* widths and sizes: doubled with 2x2 only (1x2 would stretch them one way) */
static float Wide(GLcontext context)
{
    ULONG rx;
    ULONG ry;

    Ss_Units(context, &rx, &ry);
    return (rx == ry) ? (float) rx : 1.0f;
}

void Hook_GLLineWidth(GLcontext context, GLfloat width)
{
    RglHook_GLLineWidth(context, width * Wide(context));
}

void Hook_GLPointSize(GLcontext context, GLfloat size)
{
    RglHook_GLPointSize(context, size * Wide(context));
}

/* After Core_Init (rgl.c): GL's line width and point size, 1, doubled */
void Rgl_ViewsAttach(struct Rgl *r)
{
    float f;

    Rgl_ViewsAttachBase(r);
    f = Wide((GLcontext) r);
    if (f > 1.0f)
    {
        Core_LineWidth(&r->core, f);
        Core_PointSize(&r->core, f);
    }
}

/* glGet: the program's values again */
static float Unit(GLcontext context, ULONG pname, ULONG i)
{
    ULONG rx;
    ULONG ry;

    Ss_Units(context, &rx, &ry);
    switch (pname)
    {
        case GL_VIEWPORT:
        case GL_SCISSOR_BOX:
            /* 1 and 3 are y and height; not (i & 1): GCC 6.5 tested another byte
             * of i for it (tools/check_btst.py) */
            return (float) ((i == 1 || i == 3) ? ry : rx);
        case GL_LINE_WIDTH:
        case GL_POINT_SIZE:
            return (rx == ry) ? (float) rx : 1.0f;
    }
    return 1.0f;
}

void Rglc_GetFloatv(struct Core *c, ULONG pname, float *out)
{
    ULONG i;
    ULONG n;
    float d;

    Rglc_GetFloatvBase(c, pname, out);
    n = (pname == GL_VIEWPORT || pname == GL_SCISSOR_BOX) ? 4UL
      : (pname == GL_LINE_WIDTH || pname == GL_POINT_SIZE) ? 1UL : 0UL;
    for (i = 0; i < n; i++)
    {
        d = Unit((GLcontext) c, pname, i);
        if (d > 1.0f)
            out[i] /= d;
    }
}

/* glGetIntegerv, the usual way to ask for the viewport: the doubled values
 * came through until 0.76 (found by GLBench's state.ss.get, 2026-12-27) */
void Rglc_GetIntegerv(struct Core *c, ULONG pname, LONG *out)
{
    float v[4];
    ULONG rx;
    ULONG ry;
    ULONG i;
    ULONG n;

    n = (pname == GL_VIEWPORT || pname == GL_SCISSOR_BOX) ? 4UL
      : (pname == GL_LINE_WIDTH || pname == GL_POINT_SIZE) ? 1UL : 0UL;
    Ss_Units((GLcontext) c, &rx, &ry);
    if (n == 0 || rx * ry == 1)
    {
        Rglc_GetIntegervBase(c, pname, out);
        return;
    }
    Rglc_GetFloatv(c, pname, v);
    for (i = 0; i < n; i++)
        out[i] = Core_Floor(v[i] + 0.5f);       /* as get.c rounds */
}

void SsHook_GLGetDoublev(GLcontext context, GLenum pname, GLdouble *params)
{
    ULONG i;
    ULONG n;
    float d;

    RglHook_GLGetDoublev(context, pname, params);
    if (params == NULL)
        return;
    n = (pname == GL_VIEWPORT || pname == GL_SCISSOR_BOX) ? 4UL
      : (pname == GL_LINE_WIDTH || pname == GL_POINT_SIZE) ? 1UL : 0UL;
    for (i = 0; i < n; i++)
    {
        d = Unit(context, pname, i);
        if (d > 1.0f)
            params[i] /= (GLdouble) d;
    }
}

/* --- glReadPixels: the doubled area, averaged ---------------------------------------------- */

/* Bytes a pixel of format/type, and the bytes of one component (0 for the
 * packed types, whose pixels are taken whole); 0: not handled here */
static ULONG PixelBytes(GLenum format, GLenum type, ULONG *comp)
{
    ULONG n;

    *comp = 0;
    switch (type)
    {
        case GL_UNSIGNED_BYTE_3_3_2:
        case GL_UNSIGNED_BYTE_2_3_3_REV:
            return 1;
        case GL_UNSIGNED_SHORT_5_6_5:
        case GL_UNSIGNED_SHORT_5_6_5_REV:
        case GL_UNSIGNED_SHORT_4_4_4_4:
        case GL_UNSIGNED_SHORT_4_4_4_4_REV:
        case GL_UNSIGNED_SHORT_5_5_5_1:
        case GL_UNSIGNED_SHORT_1_5_5_5_REV:
            return 2;
        case GL_UNSIGNED_INT_8_8_8_8:
        case GL_UNSIGNED_INT_8_8_8_8_REV:
        case GL_UNSIGNED_INT_10_10_10_2:
        case GL_UNSIGNED_INT_2_10_10_10_REV:
            return 4;
        case GL_UNSIGNED_BYTE:
        case GL_BYTE:
            *comp = 1;
            break;
        case GL_UNSIGNED_SHORT:
        case GL_SHORT:
            *comp = 2;
            break;
        case GL_UNSIGNED_INT:
        case GL_INT:
        case GL_FLOAT:
            *comp = 4;
            break;
        default:
            return 0;               /* GL_BITMAP and the rest: rglread.c as it is */
    }
    switch (format)
    {
        case GL_RGBA:
        case GL_BGRA:
            n = 4;
            break;
        case GL_RGB:
        case GL_BGR:
            n = 3;
            break;
        case GL_LUMINANCE_ALPHA:
            n = 2;
            break;
        case GL_RED:
        case GL_GREEN:
        case GL_BLUE:
        case GL_ALPHA:
        case GL_LUMINANCE:
        case GL_DEPTH_COMPONENT:
        case GL_COLOR_INDEX:
            n = 1;
            break;
        default:
            return 0;
    }
    return n * *comp;
}

void SsHook_GLReadPixels(GLcontext context, GLint x, GLint y, GLsizei width, GLsizei height,
                         GLenum format, GLenum type, GLvoid *pixels)
{
    struct Rgl *r;
    struct Core *c;
    UBYTE *tmp;
    UBYTE *dst;
    const UBYTE *src;
    ULONG rx, ry, bpp, comp, sw, sh, srow, rowlen, ostride, start;
    ULONG i, j, k, a, b, sum, e0, e1;
    ULONG align, prow, pspx, psrow, swap;
    LONG x1, y1;
    float fs;
    UBYTE sb[4];

    r = (struct Rgl *) context;
    Factors(r, &rx, &ry);
    bpp = PixelBytes(format, type, &comp);
    if (rx * ry == 1 || width <= 0 || height <= 0 || pixels == NULL || bpp == 0)
    {
        RglHook_GLReadPixels(context, x, y, width, height, format, type, pixels);
        return;
    }
    c = &r->core;
    sw = (ULONG) width * rx;
    sh = (ULONG) height * ry;
    srow = sw * bpp;
    tmp = (UBYTE *) AllocVec(srow * sh, MEMF_ANY);
    if (tmp == NULL)
    {
        Core_Error(c, GL_OUT_OF_MEMORY);
        return;
    }
    /* the doubled area into tmp, rows packed (alignment 1, no skips) */
    align = c->pack_align;
    prow = c->pack_row;
    pspx = c->pack_skip_px;
    psrow = c->pack_skip_rows;
    swap = c->pack_swap;
    c->pack_align = 1;
    c->pack_row = 0;
    c->pack_skip_px = 0;
    c->pack_skip_rows = 0;
    if (type == GL_FLOAT)
        c->pack_swap = 0;           /* a mean needs numbers: turned over below */
    e0 = c->error;
    c->error = GL_NO_ERROR;
    RglHook_GLReadPixels(context, x * (GLint) rx, y * (GLint) ry, (GLsizei) sw, (GLsizei) sh, format, type, tmp);
    e1 = c->error;
    c->error = (e0 != GL_NO_ERROR) ? e0 : e1;
    c->pack_align = align;
    c->pack_row = prow;
    c->pack_skip_px = pspx;
    c->pack_skip_rows = psrow;
    c->pack_swap = swap;
    if (e1 != GL_NO_ERROR)
    {
        FreeVec(tmp);
        return;
    }
    /* into the program's memory, its packing: each pixel the mean of its
     * samples (bytes and floats), or the first sample (other types). Only
     * those inside the window: the rest was not read, and the program's
     * memory stays as it is there (rglread.c) */
    x1 = (LONG) (c->target.width / rx) - x;
    y1 = (LONG) (c->target.height / ry) - y;
    if (x1 > (LONG) width)
        x1 = (LONG) width;
    if (y1 > (LONG) height)
        y1 = (LONG) height;
    rowlen = (prow != 0) ? prow : (ULONG) width;
    if (align == 0)
        align = 1;
    ostride = ((rowlen * bpp + align - 1) / align) * align;
    start = psrow * ostride + pspx * bpp;
    for (j = (y < 0) ? (ULONG) -y : 0; (LONG) j < y1; j++)
    {
        i = (x < 0) ? (ULONG) -x : 0;
        dst = (UBYTE *) pixels + start + j * ostride + i * bpp;
        for (; (LONG) i < x1; i++, dst += bpp)
        {
            src = tmp + (j * ry) * srow + (i * rx) * bpp;
            if (comp == 1)
            {
                for (k = 0; k < bpp; k++)
                {
                    sum = 0;
                    for (b = 0; b < ry; b++)
                        for (a = 0; a < rx; a++)
                            sum += src[b * srow + a * bpp + k];
                    dst[k] = (UBYTE) ((sum + (rx * ry) / 2) / (rx * ry));
                }
            }
            else if (type == GL_FLOAT)
            {
                for (k = 0; k < bpp; k += 4)
                {
                    fs = 0.0f;
                    for (b = 0; b < ry; b++)
                        for (a = 0; a < rx; a++)
                            fs += *(const float *) (src + b * srow + a * bpp + k);
                    *(float *) (dst + k) = fs / (float) (rx * ry);
                    if (swap)
                    {
                        for (a = 0; a < 4; a++)
                            sb[a] = dst[k + a];
                        for (a = 0; a < 4; a++)
                            dst[k + a] = sb[3 - a];
                    }
                }
            }
            else
                for (k = 0; k < bpp; k++)
                    dst[k] = src[k];
        }
    }
    FreeVec(tmp);
}

/* The w x h rectangle of the window at (x, y) in the program's pixels, each
 * the mean of its samples, as RGBA bytes from the bottom row (AllocVec;
 * outside the window black); NULL with the GL error raised. For the copies
 * into textures (rgl31.c), whose sizes were checked, and the shot below. */
#define SS_BAND 64
UBYTE *Ss_CopyRect(struct Rgl *r, LONG x, LONG y, LONG w, LONG h)
{
    LONG j;
    struct Core *c;
    UBYTE *buf;
    struct CoreStore st;
    ULONG before, now;

    c = &r->core;
    buf = (UBYTE *) AllocVec((ULONG) w * (ULONG) h * 4, MEMF_ANY | MEMF_CLEAR);
    if (buf == NULL)
    {
        Core_Error(c, GL_OUT_OF_MEMORY);
        return NULL;
    }
    Core31_StorePlain(c, &st);
    before = c->error;
    c->error = GL_NO_ERROR;
    for (j = 0; j < h && c->error == GL_NO_ERROR; j += SS_BAND)     /* (the samples' buffer stays small) */
        SsHook_GLReadPixels((GLcontext) r, x, y + j, (GLsizei) w, (GLsizei) (h - j < SS_BAND ? h - j : SS_BAND),
                            GL_RGBA, GL_UNSIGNED_BYTE, buf + (ULONG) j * (ULONG) w * 4);
    now = c->error;
    c->error = (before != GL_NO_ERROR) ? before : now;
    Core31_StoreBack(c, &st);
    if (now != GL_NO_ERROR)
    {
        FreeVec(buf);
        return NULL;
    }
    return buf;
}

/* --- mglWriteShotPPM: the picture the screen shows ------------------------------------------- */

static char *PutDec(char *p, ULONG v)
{
    if (v >= 10)
        p = PutDec(p, v / 10);
    *p++ = (char) ('0' + v % 10);
    return p;
}

/* Up to 0.76 the back buffer went into the file as it is, twice as tall as
 * the screen with 1 x 2 and twice as large with 2 x 2 */
void Hook_MGLWriteShotPPM(GLcontext context, char *filename)
{
    struct Rgl *r;
    UBYTE *buf;
    UBYTE *a;
    UBYTE *b;
    const UBYTE *src;
    char head[32];
    char *p;
    UBYTE t;
    ULONG rx, ry, w, h, i, j, error;
    BPTR f;

    Ss_Units(context, &rx, &ry);
    if (rx * ry == 1 || filename == NULL)
    {
        RglHook_MGLWriteShotPPM(context, filename);
        return;
    }
    r = (struct Rgl *) context;
    w = r->core.target.width / rx;
    h = r->core.target.height / ry;
    error = r->core.error;
    buf = Ss_CopyRect(r, 0, 0, (LONG) w, (LONG) h);
    r->core.error = error;                  /* no shot, no GL error: as rglread.c */
    if (buf == NULL)
        return;
    /* RGBA to RGB in place, then the top row first */
    a = buf;
    src = buf;
    for (i = 0; i < w * h; i++, src += 4)
    {
        *a++ = src[0];
        *a++ = src[1];
        *a++ = src[2];
    }
    for (j = 0; j < h / 2; j++)
    {
        a = buf + j * w * 3;
        b = buf + (h - 1 - j) * w * 3;
        for (i = 0; i < w * 3; i++)
        {
            t = a[i];
            a[i] = b[i];
            b[i] = t;
        }
    }
    p = head;
    *p++ = 'P';
    *p++ = '6';
    *p++ = '\n';
    p = PutDec(p, w);
    *p++ = ' ';
    p = PutDec(p, h);
    *p++ = '\n';
    p = PutDec(p, 255);
    *p++ = '\n';
    f = Open((STRPTR) filename, MODE_NEWFILE);
    if (f != 0)
    {
        Write(f, head, (LONG) (p - head));
        Write(f, buf, (LONG) (w * h * 3));
        Close(f);
    }
    FreeVec(buf);
}

/* --- glGetString: GL_RGL_supersample (2026-11-30) ------------------------------------------ */

/* GL_EXTENSIONS with " GL_RGL_supersample" after rglcompat.c's list, and
 * " GL_RGL_supersample_flip" (2026-12-28: this library pans with
 * supersampling, a program that wants three buffers may ask for them; up
 * to 0.77 it got the copy) -- built once; copied here so that rglcompat.o
 * keeps its bytes */
static char ss_ext[2048];
static char ss_why[96];

/* this context's supersampling: what its back buffer is, or why it is off */
static const char *Answer(struct Rgl *r)
{
    struct SsNote *n;
    ULONG rx;
    ULONG ry;

    Factors(r, &rx, &ry);
    if (rx == 2 && ry == 2)
        return "2x2";
    if (ry == 2)
        return "1x2";
    if (rx == 2)
        return "2x1";
    n = r->real ? Noted(&r->rad) : NULL;
    if (n == NULL || n->asked_x * n->asked_y <= 1 || n->why == NULL)
        return "off";
    ss_why[0] = 0;
    Append(ss_why, sizeof(ss_why), n->why);     /* "off: ..." */
    return ss_why;
}

const GLubyte *SsHook_GLGetString(GLcontext context, GLenum name)
{
    const GLubyte *s;

    if (context != NULL && name == GL_RGL_SUPERSAMPLE)
        return (const GLubyte *) Answer((struct Rgl *) context);
    s = RglHook_GLGetString(context, name);
    if (s != NULL && name == GL_EXTENSIONS)
    {
        if (ss_ext[0] == 0)
        {
            Append(ss_ext, sizeof(ss_ext), (const char *) s);
            /* _flip: three buffers by panning, _csb: by ChangeScreenBuffer */
            Append(ss_ext, sizeof(ss_ext), " GL_RGL_supersample GL_RGL_supersample_flip GL_RGL_supersample_csb");
        }
        return (const GLubyte *) ss_ext;
    }
    return s;
}

/* A filler, no code: this object grew by 2056 bytes on the way to 0.77 and by
 * 788 on 2026-12-28 (supersampling with panning), lost 52 on 2026-12-30
 * (ChangeScreenBuffer too, the way without it gone) and grew by 44 and 32 on
 * 2026-12-31 (glFinish), and what is linked behind it (rglprog.o, clrfinal.o,
 * vpparam.o: the vertex program path) keeps its 68060 cache sets, which repeat
 * every 2 KB. tools/hot_layout.py warns when this number is wrong. */
const unsigned char Rglss_Pad[2048 - 8 - 788 + 52 - 44 - 32] = { 0x52 };
