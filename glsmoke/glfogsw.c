/*
 * glfogsw.c -- GLFogSw: does a switch of GL_FOG reach the very next draw?
 *
 * 2026-12-27: GLVPLarge's scene x found small draws behind a glEnable or
 * glDisable(GL_FOG) that still had the fog, or had none yet (Hamiller, 15
 * of 369 switches; light, clip planes and colours were right). This one
 * asks the fixed function alone, without r200shaders.library: any
 * minigl.library 31 will do, RadeonGL 0.76 as well.
 *
 *   GLFogSw [SCENES=letters] [FRAMES=n] [PROBE=n]
 *
 * 200 small quads a frame, each in its cell, 20 frames a scene (FRAMES; f
 * and w a fifth of them).
 * Between two draws only what the scene names changes:
 *
 *   a  plain, fogged                    b  four plain, four fogged
 *   l  lit, fogged                      k  two clip planes, fogged
 *   c  two fog colours                  d  two fog ends
 *   m  GL_LINEAR, GL_EXP                e  as a, by glDrawElements
 *   g  a big quad, a small one          f  as a, glFlush ahead of each
 *   x  plain, lit, fogged, cut at random, now and then a glFlush
 *   y  a small glClear, a fogged quad, the fog staying on (0.2)
 * and what has to be right if only the fog is concerned:
 *   t  the alpha test off, on           u  a texture off, on
 *   w  as a, glFinish ahead of each
 *
 * The pixels are read back at the end of each frame. For each scene: how
 * many switches went which way, behind how many of them a draw was wrong,
 * and which draw behind the switch it was. Scene b tells a lost switch (all
 * four draws) from a late one (the 1st or 2nd) and an early one (the 4th).
 * MEASURED 2026-12-27, 0.76 on Hamiller: lost, in a 88 + 127 of 2000 + 2000,
 * k 207 + 0, c 7 + 174, b 5 of 1000, l, e, f, x like a; g, y, d, m, t, u, w
 * all right. With the fix, src/core/fogfinal.c, all 15 are right.
 *
 * PROBE=n is for a library built with RGL_FOGPROBE (src/r200/r2emit.h has
 * the numbers): it sets RadeonGLFogProbe for this process alone, before the
 * context opens, and takes it back at the end. Other libraries ignore it;
 * the library's log says which probe ran.
 *
 * A scene's line is printed before it draws: if the card stops, the last
 * line names what stopped it. It ends itself after 40 seconds.
 *
 * rc 0 all right, 5 stopped before the end (Ctrl-C, the time), 10 wrong
 * draws, 20 no setup. GCC only: it links the MiniGL SDK's import library.
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <dos/var.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/minigl.h>

static const char ver[] = "$VER: GLFogSw 0.2 (27.12.2026)";

#define W 640
#define H 480
#define COLS 20                     /* cells of 32 x 48 pixels */
#define LINES 10
#define CELLS (COLS * LINES)
#define NEAR 12                     /* a 16 bit screen's steps */
#define PROBE_VAR "RadeonGLFogProbe"

/* A look: one of three bases in one of five fogs, and the two of the
 * scenes t and u */
enum { NOFOG, HAZE, BLUE, FAR_END, EXPO, NFOG };
#define PLAIN 0
#define LIT   NFOG
#define CUT   (2 * NFOG)
#define ALPHA (3 * NFOG)
#define TEX   (3 * NFOG + 1)
#define NLOOK (3 * NFOG + 2)

static struct { int r, g, b; } ref[NLOOK];

static struct DateStamp begun;
static int stopped, total, others;
static GLuint tex;
static ULONG seed = 20261227UL;

static ULONG Ticks(void)
{
    struct DateStamp now;

    DateStamp(&now);
    return (ULONG) ((now.ds_Days - begun.ds_Days) * 1440L * 60L * TICKS_PER_SECOND
                    + (now.ds_Minute - begun.ds_Minute) * 60L * TICKS_PER_SECOND
                    + now.ds_Tick - begun.ds_Tick);
}

/* Ctrl-C, or 40 seconds over: the scenes end */
static int Stop(void)
{
    if (stopped)
        return 1;
    if (SetSignal(0L, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
    {
        Printf("*** Break\n");
        stopped = 1;
    }
    else if (Ticks() > 40UL * TICKS_PER_SECOND)
    {
        Printf("*** 40 seconds over\n");
        stopped = 1;
    }
    return stopped;
}

static int Random(int n)
{
    seed = seed * 1103515245UL + 12345UL;
    return (int) (((seed >> 12) & 0xfffffUL) % (ULONG) n);
}

/* --- the state: only what differs from the draw before ----------------------------- */

static int now_base, now_fog, now_alpha, now_tex;       /* what is enabled */
static int fog_blue, fog_far, fog_exp;                  /* what glFog set */

static void Switch(GLenum cap, int on)
{
    if (on)
        glEnable(cap);
    else
        glDisable(cap);
}

static void Set(int look)
{
    static GLfloat green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
    static GLfloat blue[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
    int base, fog, alpha, text;

    alpha = look == ALPHA;
    text = look == TEX;
    base = alpha || text ? PLAIN : look / NFOG * NFOG;
    fog = alpha || text ? NOFOG : look % NFOG;
    if ((base == LIT) != (now_base == LIT))
        Switch(GL_LIGHTING, base == LIT);
    if ((base == CUT) != (now_base == CUT))
    {
        Switch(GL_CLIP_PLANE0, base == CUT);
        Switch(GL_CLIP_PLANE1, base == CUT);
    }
    now_base = base;
    if (alpha != now_alpha)
        Switch(GL_ALPHA_TEST, alpha);
    now_alpha = alpha;
    if (text != now_tex)
        Switch(GL_TEXTURE_2D, text);
    now_tex = text;
    if (fog != NOFOG)
    {
        if ((fog == BLUE) != fog_blue)
        {
            fog_blue = fog == BLUE;
            glFogfv(GL_FOG_COLOR, fog_blue ? blue : green);
        }
        if ((fog == FAR_END) != fog_far)
        {
            fog_far = fog == FAR_END;
            glFogf(GL_FOG_END, fog_far ? 40.0f : 10.0f);
        }
        if ((fog == EXPO) != fog_exp)
        {
            fog_exp = fog == EXPO;
            glFogi(GL_FOG_MODE, fog_exp ? GL_EXP : GL_LINEAR);
        }
    }
    if ((fog != NOFOG) != (now_fog != NOFOG))
        Switch(GL_FOG, fog != NOFOG);
    now_fog = fog;
}

/* --- the draws ---------------------------------------------------------------------- */

static GLfloat corner[CELLS * 4][3];
static GLushort index4[CELLS * 4];

static void Corners(void)
{
    GLfloat x, y;
    int i, k;

    for (i = 0; i < CELLS; i++)
    {
        x = (GLfloat) (i % COLS * 32 + 4);
        y = (GLfloat) (i / COLS * 48 + 6);
        for (k = 0; k < 4; k++)
        {
            corner[i * 4 + k][0] = k == 1 || k == 2 ? x + 24.0f : x;
            corner[i * 4 + k][1] = k >= 2 ? y + 36.0f : y;
            corner[i * 4 + k][2] = -5.0f;
            index4[i * 4 + k] = (GLushort) (i * 4 + k);
        }
    }
}

/* the column's pixels 10 to 15 stay: both planes show in the line read */
static void Planes(int cell)
{
    GLdouble eq[4];

    eq[0] = -1.0;
    eq[1] = eq[2] = 0.0;
    eq[3] = (GLdouble) (cell % COLS * 32 + 16);
    glClipPlane(GL_CLIP_PLANE0, eq);
    eq[0] = 1.0;
    eq[3] = (GLdouble) -(cell % COLS * 32 + 10);
    glClipPlane(GL_CLIP_PLANE1, eq);
}

static void Cell(int cell, int look, int elements)
{
    int k;

    if (look >= CUT && look < CUT + NFOG)
        Planes(cell);
    Set(look);
    if (elements)
    {
        glDrawElements(GL_QUADS, 4, GL_UNSIGNED_SHORT, index4 + cell * 4);
        return;
    }
    glBegin(GL_QUADS);
    for (k = 0; k < 4; k++)
        glVertex3f(corner[cell * 4 + k][0], corner[cell * 4 + k][1], -5.0f);
    glEnd();
}

/* a plain cell by glClear: its registers have no fog, GL's state keeps it */
static void Blank(int cell)
{
    glClearColor(200.0f / 255.0f, 40.0f / 255.0f, 120.0f / 255.0f, 1.0f);
    glScissor(cell % COLS * 32 + 4, cell / COLS * 48 + 6, 24, 36);
    glEnable(GL_SCISSOR_TEST);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
}

/* the left half of the picture; nobody reads it */
static void Big(int look)
{
    Set(look);
    glBegin(GL_QUADS);
    glVertex3f(0.0f, 0.0f, -5.0f);
    glVertex3f(316.0f, 0.0f, -5.0f);
    glVertex3f(316.0f, 480.0f, -5.0f);
    glVertex3f(0.0f, 480.0f, -5.0f);
    glEnd();
}

/* --- the pixels ---------------------------------------------------------------------- */

static GLubyte line[LINES][W * 4];

static void Grab(void)
{
    int i;

    for (i = 0; i < LINES; i++)
        glReadPixels(0, i * 48 + 24, W, 1, GL_RGBA, GL_UNSIGNED_BYTE, line[i]);
}

static const GLubyte *At(int cell, int dx)
{
    return &line[cell / COLS][(cell % COLS * 32 + dx) * 4];
}

static int Is(const GLubyte *p, int r, int g, int b, int near)
{
    return p[0] <= r + near && p[0] >= r - near && p[1] <= g + near && p[1] >= g - near
        && p[2] <= b + near && p[2] >= b - near;
}

/* the cell shows this look: its colour in the middle, at both sides the
 * same or, cut by the planes, black */
static int Shows(int cell, int look)
{
    int r, g, b;

    r = ref[look].r;
    g = ref[look].g;
    b = ref[look].b;
    if (!Is(At(cell, 13), r, g, b, NEAR))
        return 0;
    if (look >= CUT && look < CUT + NFOG)
        r = g = b = 0;
    return Is(At(cell, 6), r, g, b, NEAR) && Is(At(cell, 23), r, g, b, NEAR);
}

/* What each look has to be, worked out, and what the card makes of it alone
 * between two glFinish: the scenes compare with the card's. */
static int References(void)
{
    static const int fogs[NFOG][4] = {      /* the colour's share in 1/1000, the fog's colour */
        { 1000, 0, 0, 0 }, { 500, 0, 255, 0 }, { 500, 0, 0, 255 }, { 875, 0, 255, 0 }, { 135, 0, 255, 0 }
    };
    static const int bases[3][3] = { { 200, 40, 120 }, { 128, 0, 191 }, { 200, 40, 120 } };
    const GLubyte *p;
    int look, f, r, g, b, ok;

    ok = 1;
    glClear(GL_COLOR_BUFFER_BIT);
    for (look = 0; look < NLOOK; look++)
    {
        glFinish();
        Cell(look, look, 0);
        glFinish();
    }
    Grab();
    for (look = 0; look < NLOOK; look++)
    {
        r = g = b = 0;                      /* ALPHA: nothing passes */
        if (look == TEX)
        {
            r = 100;
            g = 40;
            b = 30;
        }
        else if (look != ALPHA)
        {
            f = look % NFOG;
            r = (bases[look / NFOG][0] * fogs[f][0] + fogs[f][1] * (1000 - fogs[f][0])) / 1000;
            g = (bases[look / NFOG][1] * fogs[f][0] + fogs[f][2] * (1000 - fogs[f][0])) / 1000;
            b = (bases[look / NFOG][2] * fogs[f][0] + fogs[f][3] * (1000 - fogs[f][0])) / 1000;
        }
        p = At(look, 13);
        ref[look].r = p[0];
        ref[look].g = p[1];
        ref[look].b = p[2];
        if (!Is(p, r, g, b, 20) || !Shows(look, look))
        {
            Printf("  look %ld alone is %ld %ld %ld, has to be %ld %ld %ld\n", (LONG) look, (LONG) p[0],
                   (LONG) p[1], (LONG) p[2], (LONG) r, (LONG) g, (LONG) b);
            ok = 0;
        }
    }
    Printf("alone: plain %ld %ld %ld, fogged %ld %ld %ld\n", (LONG) ref[PLAIN].r, (LONG) ref[PLAIN].g,
           (LONG) ref[PLAIN].b, (LONG) ref[HAZE].r, (LONG) ref[HAZE].g, (LONG) ref[HAZE].b);
    return ok;
}

/* --- the scenes ---------------------------------------------------------------------- */

#define ELEMENTS 1
#define BIGS     2
#define FLUSHES  4
#define FINISHES 8
#define RANDOM   16
#define CLEARS   32

static const struct Scene {
    char letter;
    const char *text;
    const char *to[2];              /* the two sides of the switch */
    int look[2];
    int run;                        /* draws between two switches */
    int flags;
} scenes[] = {
    { 'a', "plain, fogged in turn", { "plain", "fogged" }, { PLAIN, HAZE }, 1, 0 },
    { 'b', "four plain, four fogged", { "plain", "fogged" }, { PLAIN, HAZE }, 4, 0 },
    { 'l', "lit, fogged in turn", { "lit", "fogged" }, { LIT, HAZE }, 1, 0 },
    { 'k', "two clip planes, fogged in turn", { "cut", "fogged" }, { CUT, HAZE }, 1, 0 },
    { 'c', "fog on, two colours in turn", { "green", "blue" }, { HAZE, BLUE }, 1, 0 },
    { 'd', "fog on, two ends in turn", { "near", "far" }, { HAZE, FAR_END }, 1, 0 },
    { 'm', "fog on, GL_LINEAR and GL_EXP in turn", { "linear", "exp" }, { HAZE, EXPO }, 1, 0 },
    { 'e', "plain, fogged by glDrawElements", { "plain", "fogged" }, { PLAIN, HAZE }, 1, ELEMENTS },
    { 'g', "a big quad, then a small one", { "small plain", "small fogged" }, { PLAIN, HAZE }, 1, BIGS },
    { 'f', "plain, fogged, a glFlush ahead of each", { "plain", "fogged" }, { PLAIN, HAZE }, 1, FLUSHES },
    { 'x', "plain, lit, fogged, cut at random", { "no fog", "fogged" }, { PLAIN, HAZE }, 1, RANDOM },
    { 'y', "a small glClear, fogged in turn, the fog on", { "clear", "fogged" }, { PLAIN, HAZE }, 1, CLEARS },
    { 't', "control: alpha test off, on in turn", { "off", "on" }, { PLAIN, ALPHA }, 1, 0 },
    { 'u', "control: texture off, on in turn", { "off", "on" }, { PLAIN, TEX }, 1, 0 },
    { 'w', "control: plain, fogged, a glFinish ahead of each", { "plain", "fogged" }, { PLAIN, HAZE }, 1, FINISHES }
};
#define NSCENE ((int) (sizeof(scenes) / sizeof(scenes[0])))

/* the look the wrong cell shows instead: the scene's other side on the same
 * base, -1 for something else */
static int Instead(const struct Scene *s, int cell, int look, int side)
{
    int like;

    like = s->look[1 - side];
    if (s->look[1] < NFOG && look < ALPHA)
        like = look / NFOG * NFOG + like % NFOG;
    return Shows(cell, like) ? like : -1;
}

static void Run(const struct Scene *s, int frames)
{
    static int seq[CELLS], where[CELLS];
    int sides[2], wrong[2], behind[4];
    int f, i, n, side, last, pos, hit, other, shown, look, like;
    const GLubyte *p;
    ULONG t;

    Printf("%lc  %s\n", (LONG) s->letter, (LONG) s->text);
    Flush(Output());                        /* on paper before the card gets it */
    sides[0] = sides[1] = wrong[0] = wrong[1] = 0;
    behind[0] = behind[1] = behind[2] = behind[3] = 0;
    other = shown = pos = hit = 0;
    last = -1;
    look = -1;
    n = CELLS;
    if (s->flags & BIGS)
        n = CELLS / 2;                      /* the right half */
    if (s->flags & (FLUSHES | FINISHES))
        frames = (frames + 4) / 5;          /* 200 locks a frame, 5 ms each on Hamiller */
    t = Ticks();
    for (f = 0; f < frames && !Stop(); f++)
    {
        glClear(GL_COLOR_BUFFER_BIT);
        for (i = 0; i < n; i++)
        {
            where[i] = i;
            side = i / s->run & 1;
            if (s->flags & BIGS)
            {
                side = f & 1;
                where[i] = i / (COLS / 2) * COLS + COLS / 2 + i % (COLS / 2);
                Big(s->look[1 - side]);
            }
            if (s->flags & RANDOM)
            {
                do
                {
                    like = Random(4);
                    like = like == 0 ? PLAIN : like == 1 ? LIT : like == 2 ? CUT : HAZE;
                } while (like == look);
                look = like;
            }
            else
                look = s->look[side];
            seq[i] = look;
            if ((s->flags & FLUSHES) || ((s->flags & RANDOM) && Random(12) == 0))
                glFlush();
            if (s->flags & FINISHES)
                glFinish();
            if ((s->flags & CLEARS) && look == PLAIN)
                Blank(where[i]);
            else
                Cell(where[i], look, s->flags & ELEMENTS);
        }
        Grab();
        for (i = 0; i < n; i++)
        {
            side = seq[i] == s->look[1];
            if (side != last || (s->flags & BIGS))
            {
                sides[side]++;
                pos = hit = 0;
            }
            else
                pos++;
            last = side;
            if (Shows(where[i], seq[i]))
                continue;
            like = Instead(s, where[i], seq[i], side);
            if (like < 0)
                other++;
            else
            {
                behind[pos > 3 ? 3 : pos]++;
                if (!hit)
                    wrong[side]++;
                hit = 1;
            }
            if (shown++ < 4)
            {
                p = At(where[i], 13);
                Printf("     frame %ld draw %ld: %ld %ld %ld, want %ld %ld %ld%s\n", (LONG) f, (LONG) i,
                       (LONG) p[0], (LONG) p[1], (LONG) p[2], (LONG) ref[seq[i]].r, (LONG) ref[seq[i]].g,
                       (LONG) ref[seq[i]].b, (LONG) (like < 0 ? ", neither of the two" : ""));
            }
        }
        mglSwitchDisplay();
    }
    t = Ticks() - t;
    if (f == 0)
        return;
    Printf("   to %s %ld, wrong %ld; to %s %ld, wrong %ld", (LONG) s->to[0], (LONG) sides[0], (LONG) wrong[0],
           (LONG) s->to[1], (LONG) sides[1], (LONG) wrong[1]);
    if (wrong[0] + wrong[1] != 0)
        Printf("; draws behind the switch: 1st %ld, 2nd %ld, 3rd %ld, later %ld", (LONG) behind[0],
               (LONG) behind[1], (LONG) behind[2], (LONG) behind[3]);
    if (other != 0)
        Printf("; %ld draws wrong in another way", (LONG) other);
    Printf(" (%ld ms a frame)\n", (LONG) (t * 20UL / (ULONG) f));
    Flush(Output());
    total += wrong[0] + wrong[1];
    others += other;
}

static int Wanted(const char *letters, char c)
{
    if (letters == NULL)
        return 1;
    while (*letters != '\0')
        if (*letters++ == c)
            return 1;
    return 0;
}

static void State(void)
{
    static GLfloat amb[4] = { 0.0f, 0.0f, 0.75f, 1.0f };
    static GLfloat dif[4] = { 0.5f, 0.0f, 0.0f, 1.0f };
    static GLfloat white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    static GLfloat dir[4] = { 0.0f, 0.0f, 1.0f, 0.0f };
    static GLfloat green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
    static GLubyte texel[8 * 8 * 4];
    int i;

    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (GLdouble) W, 0.0, (GLdouble) H, 1.0, 20.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_DITHER);
    glDisable(GL_CULL_FACE);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    glLightfv(GL_LIGHT0, GL_POSITION, dir);
    glEnable(GL_LIGHT0);
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, white);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 0.0f);
    glFogf(GL_FOG_END, 10.0f);
    glFogf(GL_FOG_DENSITY, 0.4f);
    glFogfv(GL_FOG_COLOR, green);
    glAlphaFunc(GL_GREATER, 0.5f);
    for (i = 0; i < 8 * 8 * 4; i += 4)
    {
        texel[i] = 128;                     /* times plain: 100 40 30 */
        texel[i + 1] = 255;
        texel[i + 2] = 64;
        texel[i + 3] = 255;
    }
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    Corners();
    glVertexPointer(3, GL_FLOAT, 0, corner);
    glEnableClientState(GL_VERTEX_ARRAY);
    glColor4ub(200, 40, 120, 64);           /* its alpha fails scene t's test */
    glNormal3f(0.0f, 0.0f, 1.0f);
    glTexCoord2f(0.5f, 0.5f);
}

static int Scenes(const char *letters, int frames)
{
    GLenum e;
    int i, ok;

    State();
    ok = References();
    if (!ok)
        Printf("A look is wrong already when it is drawn alone: read those lines first\n");
    for (i = 0; i < NSCENE && !stopped; i++)
        if (Wanted(letters, scenes[i].letter))
            Run(&scenes[i], frames);
    Set(PLAIN);
    glDeleteTextures(1, &tex);
    glFinish();
    e = glGetError();
    if (e != GL_NO_ERROR)
        Printf("GL error 0x%04lx\n", (LONG) e);
    return ok && e == GL_NO_ERROR;
}

int main(void)
{
    static LONG args[3];
    static char old[32];
    struct RDArgs *rda;
    int rc, setup, ok, had, frames;

    (void) ver;
    rda = ReadArgs((STRPTR) "SCENES/K,FRAMES/K/N,PROBE/K", args, NULL);
    if (rda == NULL)
    {
        PrintFault(IoErr(), (STRPTR) "GLFogSw");
        return 20;
    }
    DateStamp(&begun);
    frames = args[1] ? (int) *(LONG *) args[1] : 20;
    if (frames < 1)
        frames = 1;
    had = -1;
    if (args[2])
    {
        /* the shell's own process: what it had comes back at the end */
        had = GetVar((STRPTR) PROBE_VAR, (STRPTR) old, sizeof(old), GVF_LOCAL_ONLY) >= 0;
        if (!SetVar((STRPTR) PROBE_VAR, (STRPTR) args[2], -1, GVF_LOCAL_ONLY))
            Printf("GLFogSw: PROBE could not be set\n");
        Printf("probe %s asked for\n", args[2]);
    }
    setup = ok = 0;
    if (MiniGLOpen())
    {
        if (mglCreateContext(0, 0, W, H))
        {
            setup = 1;
            Printf("GLFogSw: %s, %s\n", (LONG) glGetString(GL_RENDERER), (LONG) glGetString(GL_VERSION));
            Flush(Output());
            ok = Scenes((const char *) args[0], frames);
            mglDeleteContext();
        }
        else
            Printf("GLFogSw: no context\n");
        MiniGLClose();
    }
    else
        Printf("GLFogSw: no minigl.library\n");
    if (had == 1)
        SetVar((STRPTR) PROBE_VAR, (STRPTR) old, -1, GVF_LOCAL_ONLY);
    else if (had == 0)
        DeleteVar((STRPTR) PROBE_VAR, GVF_LOCAL_ONLY);
    FreeArgs(rda);
    if (!setup)
        return 20;
    rc = total || others || !ok ? 10 : stopped ? 5 : 0;
    Printf("GLFogSw: %ld switches wrong, %ld draws wrong in another way%s\n", (LONG) total, (LONG) others,
           (LONG) (stopped ? ", stopped" : ""));
    return rc;
}
