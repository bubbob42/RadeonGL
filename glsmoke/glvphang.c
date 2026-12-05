/*
 * glvphang.c -- GLVPHang: a probe for two r200shaders leads (2026-12-05,
 * branch shader-probes from RadeonGL 0.60; docs/TODO.md "Open leads from
 * GLQuake's card effects step 2").
 *
 * GLQuake's water on the card (turb.vp) hung the R200 5-7 times a demo
 * (watchdog resets, SE busy) while the program wrote result.color, and cost
 * 9 % even without that write. This draws GLQuake's frame reduced: WORLD
 * locked draws of a two-texture mesh with the fixed function (the world
 * chunks), then WATER draws of a one-texture mesh under a vertex program
 * (the water chunks), then a few immediate quads (the HUD), FRAMES times.
 * One thing changes at a time:
 *
 *   MODE 0  locked, the program writes result.color, no colour array
 *           (GLQuake's case)
 *   MODE 1  locked, no colour write (probe_plain.vp)
 *   MODE 2  NOT locked (plain glDrawElements), colour write
 *   MODE 3  locked, colour write, with a colour array
 *   MODE 4  locked, no program at all (the fixed function: the cost base)
 *   PER     the program on and off around every water draw, not once a frame
 *   UNIT1   texture unit 1 left on (with its coordinates) for the water
 *   NOSTATIC the water drawn without GL_RGL_STATIC_ARRAYS_HINT
 *   BIG     the water as 3 x 3 vertices: eight triangles over the whole
 *           screen, as GLQuake's barely subdivided water (long to raster)
 *   REPLACE unit 0's texture environment GL_REPLACE for the water, as
 *           GLQuake draws opaque water
 *
 * Prints the frames and the seconds; the hangs are in the library's log
 * (RadeonGLLog: "frames that never ended", the watchdog's resets).
 * rc 0, 20 no setup.
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/minigl.h>
#include <proto/r200shaders.h>
#include <r200shaders.h>
#include "vp_probe_color.h"         /* build/glsmoke: tools/vpcompile.py --c-array */
#include "vp_probe_plain.h"

static const char ver[] = "$VER: GLVPHang 0.1 (05.12.2026)";

#define W 320
#define H 240
#define VS 7                        /* floats a vertex, GLQuake's VERTEXSIZE */
#define GW 30                       /* the world mesh: GW x GW vertices */
#define WW 20                       /* the water mesh */
#define STATIC_HINT 0x52474c01      /* GL_RGL_STATIC_ARRAYS_HINT */

struct Library *R200ShadersBase;

static GLfloat world[GW * GW * VS];
static GLfloat water[WW * WW * VS];
static GLubyte watercol[WW * WW * 4];
static GLushort worldidx[(GW - 1) * (GW - 1) * 6];
static GLushort wateridx[(WW - 1) * (WW - 1) * 6];
static GLubyte tex0[32 * 32 * 3];
static GLubyte tex1[32 * 32 * 3];

static void Grid(GLfloat *v, GLushort *idx, int n, GLfloat z)
{
    int x, y, k;

    for (y = 0; y < n; y++)
        for (x = 0; x < n; x++)
        {
            k = (y * n + x) * VS;
            v[k + 0] = -1.0f + 2.0f * (GLfloat) x / (GLfloat) (n - 1);
            v[k + 1] = -1.0f + 2.0f * (GLfloat) y / (GLfloat) (n - 1);
            v[k + 2] = z;
            v[k + 3] = (GLfloat) x * 0.25f;
            v[k + 4] = (GLfloat) y * 0.25f;
            v[k + 5] = (GLfloat) x / (GLfloat) n;
            v[k + 6] = (GLfloat) y / (GLfloat) n;
        }
    k = 0;
    for (y = 0; y < n - 1; y++)
        for (x = 0; x < n - 1; x++)
        {
            idx[k++] = (GLushort) (y * n + x);
            idx[k++] = (GLushort) (y * n + x + 1);
            idx[k++] = (GLushort) ((y + 1) * n + x);
            idx[k++] = (GLushort) (y * n + x + 1);
            idx[k++] = (GLushort) ((y + 1) * n + x + 1);
            idx[k++] = (GLushort) ((y + 1) * n + x);
        }
}

static void Pointers(GLfloat *v, int two)
{
    glVertexPointer(3, GL_FLOAT, VS * sizeof(GLfloat), v);
    glTexCoordPointer(2, GL_FLOAT, VS * sizeof(GLfloat), v + 3);
    glClientActiveTextureARB(GL_TEXTURE1_ARB);
    if (two)
    {
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glTexCoordPointer(2, GL_FLOAT, VS * sizeof(GLfloat), v + 5);
    }
    else
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glClientActiveTextureARB(GL_TEXTURE0_ARB);
}

int main(void)
{
    static const char tmpl[] = "MODE/N,FRAMES/N,WORLD/N,WATER/N,PER/S,UNIT1/S,NOSTATIC/S,BIG/S,REPLACE/S";
    LONG args[9] = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    struct RDArgs *rda;
    struct DateStamp t0, t1;
    GLuint tx[2];
    ULONG prog[2];
    GLfloat col[4];
    LONG mode, frames, nworld, nwater, per, unit1, nostatic, big, replace, f, i, ticks;
    LONG wn, wv, wi;

    (void) ver;
    rda = ReadArgs((STRPTR) tmpl, args, NULL);
    if (rda == NULL)
    {
        PrintFault(IoErr(), (STRPTR) "GLVPHang");
        return 20;
    }
    mode = args[0] ? *(LONG *) args[0] : 0;
    frames = args[1] ? *(LONG *) args[1] : 600;
    nworld = args[2] ? *(LONG *) args[2] : 20;
    nwater = args[3] ? *(LONG *) args[3] : 2;
    per = args[4] != 0;
    unit1 = args[5] != 0;
    nostatic = args[6] != 0;
    big = args[7] != 0;
    replace = args[8] != 0;
    FreeArgs(rda);

    if (!MiniGLOpen())
    {
        PutStr("GLVPHang: no minigl.library\n");
        return 20;
    }
    if (!mglCreateContext(0, 0, W, H))
    {
        PutStr("GLVPHang: no context\n");
        MiniGLClose();
        return 20;
    }
    R200ShadersBase = OpenLibrary((STRPTR) R200SHADERS_NAME, R200SHADERS_VERSION);
    if (R200ShadersBase == NULL)
    {
        PutStr("GLVPHang: no r200shaders.library\n");
        mglDeleteContext();
        MiniGLClose();
        return 20;
    }

    Grid(world, worldidx, GW, -0.5f);
    wn = big ? 3 : WW;
    Grid(water, wateridx, (int) wn, -0.4f);
    wv = wn * wn;
    wi = (wn - 1) * (wn - 1) * 6;
    for (i = 0; i < WW * WW * 4; i++)
        watercol[i] = (GLubyte) ((i & 3) == 3 ? 255 : 128 + (i & 63));
    for (i = 0; i < 32 * 32 * 3; i++)
    {
        tex0[i] = (GLubyte) ((i * 7) & 255);
        tex1[i] = (GLubyte) (128 + ((i * 3) & 127));
    }

    glGenTextures(2, tx);
    glBindTexture(GL_TEXTURE_2D, tx[0]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 32, 32, 0, GL_RGB, GL_UNSIGNED_BYTE, tex0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glActiveTextureARB(GL_TEXTURE1_ARB);
    glBindTexture(GL_TEXTURE_2D, tx[1]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 32, 32, 0, GL_RGB, GL_UNSIGNED_BYTE, tex1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glActiveTextureARB(GL_TEXTURE0_ARB);

    r2sGenProgramsARB(2, prog);
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[0]);
    r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, (LONG) sizeof(vp_probe_color), vp_probe_color);
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[1]);
    r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, (LONG) sizeof(vp_probe_plain), vp_probe_plain);
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, 0);
    if (glGetError() != GL_NO_ERROR)
    {
        Printf("GLVPHang: a program refused: %s\n", (LONG) r2sGetProgramErrorStringARB());
        r2sDeleteProgramsARB(2, prog);
        CloseLibrary(R200ShadersBase);
        mglDeleteContext();
        MiniGLClose();
        return 20;
    }
    col[0] = col[1] = col[2] = 1.0f;
    col[3] = 1.0f;

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_DEPTH_TEST);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);

    Printf("GLVPHang: MODE %ld, %ld frames, %ld world + %ld water draws a frame%s%s%s%s%s\n",
           mode, frames, nworld, nwater, (LONG) (big ? ", big water" : ""), (LONG) (replace ? ", REPLACE" : ""),
           (LONG) (per ? ", the program per draw" : ""), (LONG) (unit1 ? ", unit 1 on" : ""),
           (LONG) (nostatic ? ", no static hint" : ""));
    DateStamp(&t0);
    for (f = 0; f < frames; f++)
    {
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        /* the world: two units, locked, the static hint */
        glActiveTextureARB(GL_TEXTURE1_ARB);
        glEnable(GL_TEXTURE_2D);
        glActiveTextureARB(GL_TEXTURE0_ARB);
        glEnable(GL_TEXTURE_2D);
        glDisableClientState(GL_COLOR_ARRAY);
        Pointers(world, 1);
        glHint(STATIC_HINT, GL_NICEST);
        for (i = 0; i < nworld; i++)
        {
            glLockArraysEXT(0, GW * GW);
            glDrawElements(GL_TRIANGLES, (GW - 1) * (GW - 1) * 6, GL_UNSIGNED_SHORT, worldidx);
            glUnlockArraysEXT();
        }
        glHint(STATIC_HINT, GL_DONT_CARE);

        /* the water: unit 0 only (UNIT1: both), under a program (MODE 4: none) */
        if (!unit1)
        {
            glActiveTextureARB(GL_TEXTURE1_ARB);
            glDisable(GL_TEXTURE_2D);
            glActiveTextureARB(GL_TEXTURE0_ARB);
        }
        Pointers(water, unit1);
        if (replace)
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        if (mode == 3)
        {
            glEnableClientState(GL_COLOR_ARRAY);
            glColorPointer(4, GL_UNSIGNED_BYTE, 0, watercol);
        }
        if (mode != 4 && !per)
        {
            r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[mode == 1 ? 1 : 0]);
            r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 0, col);
            r2sEnable(GL_VERTEX_PROGRAM_ARB);
        }
        if (!nostatic && mode != 2)
            glHint(STATIC_HINT, GL_NICEST);
        for (i = 0; i < nwater; i++)
        {
            if (mode != 4 && per)
            {
                r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[mode == 1 ? 1 : 0]);
                r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 0, col);
                r2sEnable(GL_VERTEX_PROGRAM_ARB);
            }
            if (mode != 2)
                glLockArraysEXT(0, wv);
            glDrawElements(GL_TRIANGLES, wi, GL_UNSIGNED_SHORT, wateridx);
            if (mode != 2)
                glUnlockArraysEXT();
            if (mode != 4 && per)
                r2sDisable(GL_VERTEX_PROGRAM_ARB);
        }
        if (!nostatic && mode != 2)
            glHint(STATIC_HINT, GL_DONT_CARE);
        if (mode != 4 && !per)
            r2sDisable(GL_VERTEX_PROGRAM_ARB);
        if (mode == 3)
            glDisableClientState(GL_COLOR_ARRAY);
        if (replace)
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

        /* the HUD: immediate quads, unit 0 */
        glActiveTextureARB(GL_TEXTURE1_ARB);
        glDisable(GL_TEXTURE_2D);
        glActiveTextureARB(GL_TEXTURE0_ARB);
        glBegin(GL_QUADS);
        for (i = 0; i < 4; i++)
        {
            GLfloat x = -0.9f + 0.4f * (GLfloat) i;

            glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
            glTexCoord2f(0.0f, 0.0f);
            glVertex3f(x, -0.95f, 0.0f);
            glTexCoord2f(1.0f, 0.0f);
            glVertex3f(x + 0.3f, -0.95f, 0.0f);
            glTexCoord2f(1.0f, 1.0f);
            glVertex3f(x + 0.3f, -0.8f, 0.0f);
            glTexCoord2f(0.0f, 1.0f);
            glVertex3f(x, -0.8f, 0.0f);
        }
        glEnd();
        mglSwitchDisplay();
    }
    DateStamp(&t1);
    ticks = (t1.ds_Days - t0.ds_Days) * 24 * 60 * 60 * TICKS_PER_SECOND
          + (t1.ds_Minute - t0.ds_Minute) * 60 * TICKS_PER_SECOND + (t1.ds_Tick - t0.ds_Tick);
    Printf("GLVPHang: %ld frames in %ld.%02ld s, GL error 0x%04lx\n", frames,
           ticks / TICKS_PER_SECOND, (ticks % TICKS_PER_SECOND) * 100 / TICKS_PER_SECOND, (LONG) glGetError());

    r2sDisable(GL_VERTEX_PROGRAM_ARB);
    r2sDeleteProgramsARB(2, prog);
    glDeleteTextures(2, tx);
    CloseLibrary(R200ShadersBase);
    mglDeleteContext();
    MiniGLClose();
    return 0;
}
