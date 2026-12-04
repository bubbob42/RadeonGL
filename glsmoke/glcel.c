/*
 * glcel.c -- GLCel: a cel look through r200shaders.library (2026-12-04),
 * for Archipel's GL concept: banded light, ink outlines, fog, on its
 * low-poly models (its own designs; tools/obj2cel.py makes cel_models.h
 * from copies in build/celdemo, never committed here).
 *
 * Per frame, two passes over every object:
 *   1. cel: vertex program cel.vp (N.L into a ramp texture's coordinate,
 *      a fog factor into the colour's alpha), fragment shader: ramp x
 *      colour, then towards the fog colour -- the ramp's few hard bands
 *      (GL_NEAREST) make the steps of light;
 *   2. ink: vertex program outline.vp, the shell pushed out along normals
 *      averaged over each position, front faces culled, no fragment shader.
 * Each object is one glDrawArrays inside glLockArraysEXT: unlocked, MiniGL
 * draws glDrawArrays vertex by vertex (~100K vertices a second, arrayrun.c);
 * locked, the run goes to the card from the upload cache -- and since a
 * lit layout (cel.vp reads the normal) is cached only by its arrays'
 * addresses, GL_RGL_STATIC_ARRAYS_HINT promises they never change (the
 * models are constant, the colour arrays filled once). Without the hint
 * every vertex went into the stream again every frame: 215 KB a frame over
 * the bus, 8.1 fps on Hamiller (2026-12-04). NOLOCK draws unlocked, to
 * compare.
 * Without r200shaders.library (another MiniGL, the PiStorm): the fixed
 * function's flat light and fog, no outlines.
 *
 *   GLCel [SECONDS n] [SHOT file] [SHOTFRAME n] [FF] [NOINK] [WIDTH px] [NOLOCK]
 *
 * Prints frames, seconds, fps and triangles a second; SHOT writes frame
 * SHOTFRAME (default 30) as a PPM (glReadPixels: the null card has none).
 * rc 0, 20 no setup.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/minigl.h>
#include <proto/r200shaders.h>
#include <r200shaders.h>
#include <math.h>
#include "cel_models.h"             /* build/celdemo: tools/obj2cel.py */
#include "vp_cel.h"                 /* build/glsmoke: tools/vpcompile.py --c-array */
#include "vp_outline.h"

#ifndef GL_PRIMARY_COLOR_ARB
#define GL_PRIMARY_COLOR_ARB 0x8577     /* MiniGL's gl.h lacks it (GLFProg the same) */
#endif
#ifndef GL_TEXTURE0_ARB
#define GL_TEXTURE0_ARB 0x84C0
#endif
#ifndef GL_RGL_STATIC_ARRAYS_HINT
#define GL_RGL_STATIC_ARRAYS_HINT 0x52474c01UL      /* RadeonGL: arrays never change */
#endif

static const char ver[] = "$VER: GLCel 0.1 (04.12.2026)";

#define W 640
#define H 480

struct Library *R200ShadersBase;

/* --- the models and the scene ---------------------------------------------- */

struct Model
{
    const char *name;
    ULONG n;                        /* vertices (triangles x 3) */
    const float *pos, *nrm, *avg;
    const UBYTE *mat;
};

static const struct Model models[] =
{
    { "bs1", CEL_BS1_N, cel_bs1_pos, cel_bs1_nrm, cel_bs1_avg, cel_bs1_mat },
    { "jet", CEL_JET_N, cel_jet_pos, cel_jet_nrm, cel_jet_avg, cel_jet_mat },
    { "hover", CEL_HOVER_N, cel_hover_pos, cel_hover_nrm, cel_hover_avg, cel_hover_mat },
    { "freighter", CEL_FREIGHTER_N, cel_freighter_pos, cel_freighter_nrm, cel_freighter_avg, cel_freighter_mat },
    { "tower", CEL_TOWER_N, cel_tower_pos, cel_tower_nrm, cel_tower_avg, cel_tower_mat },
    { "radar", CEL_RADAR_N, cel_radar_pos, cel_radar_nrm, cel_radar_avg, cel_radar_mat },
    { "harbour", CEL_HARBOUR_N, cel_harbour_pos, cel_harbour_nrm, cel_harbour_avg, cel_harbour_mat },
    { "airstrip", CEL_AIRSTRIP_N, cel_airstrip_pos, cel_airstrip_nrm, cel_airstrip_avg, cel_airstrip_mat },
    { "cannon", CEL_CANNON_N, cel_cannon_pos, cel_cannon_nrm, cel_cannon_avg, cel_cannon_mat },
    { "isle", CEL_ISLE_N, cel_isle_pos, cel_isle_nrm, cel_isle_avg, cel_isle_mat }
};
enum { M_BS1, M_JET, M_HOVER, M_FREIGHTER, M_TOWER, M_RADAR, M_HARBOUR, M_AIRSTRIP, M_CANNON, M_ISLE, M_COUNT };

/* the owners' colours (Archipel's concept palette): P1 blue, P2 ochre */
static const UBYTE side_rgb[2][3] = { { 0x22, 0x66, 0xcc }, { 0xcc, 0x77, 0x22 } };

struct Obj
{
    int model;
    int side;                       /* 0 P1, 1 P2 */
    float x, y, z, yaw;             /* metres, degrees (clockwise from +Z seen from above) */
    int ink;                        /* outlined */
};

#define NOBJ 12
static struct Obj objs[NOBJ];
static int nobj;

/* colour arrays per model and side (the side colour put in) */
static UBYTE *colours[M_COUNT][2];

static void Add(int model, int side, float x, float y, float z, float yaw, int ink)
{
    struct Obj *o;

    if (nobj >= NOBJ)
        return;
    o = &objs[nobj++];
    o->model = model;
    o->side = side;
    o->x = x;
    o->y = y;
    o->z = z;
    o->yaw = yaw;
    o->ink = ink;
}

/* The island's height under (x, z): the triangle above it, else 0 */
static float IsleHeight(float x, float z)
{
    const float *p;
    ULONG i;
    float d, a, b, c;

    p = cel_isle_pos;
    for (i = 0; i + 2 < CEL_ISLE_N; i += 3)
    {
        const float *v0 = p + i * 3, *v1 = p + i * 3 + 3, *v2 = p + i * 3 + 6;

        d = (v1[2] - v2[2]) * (v0[0] - v2[0]) + (v2[0] - v1[0]) * (v0[2] - v2[2]);
        if (d == 0.0f)
            continue;
        a = ((v1[2] - v2[2]) * (x - v2[0]) + (v2[0] - v1[0]) * (z - v2[2])) / d;
        b = ((v2[2] - v0[2]) * (x - v2[0]) + (v0[0] - v2[0]) * (z - v2[2])) / d;
        c = 1.0f - a - b;
        if (a >= 0.0f && b >= 0.0f && c >= 0.0f)
            return a * v0[1] + b * v1[1] + c * v2[1];
    }
    return 0.0f;
}

static void BuildColours(void)
{
    ULONG i, n;
    int m, s, k;
    UBYTE *c;

    for (m = 0; m < M_COUNT; m++)
        for (s = 0; s < 2; s++)
        {
            n = models[m].n;
            c = (UBYTE *) AllocVec(n * 4, MEMF_ANY);
            colours[m][s] = c;
            if (c == NULL)
                continue;
            for (i = 0; i < n; i++)
            {
                k = models[m].mat[i];
                if (k == CEL_MAT_SIDE)
                {
                    c[i * 4 + 0] = side_rgb[s][0];
                    c[i * 4 + 1] = side_rgb[s][1];
                    c[i * 4 + 2] = side_rgb[s][2];
                }
                else
                {
                    c[i * 4 + 0] = cel_mats[k][0];
                    c[i * 4 + 1] = cel_mats[k][1];
                    c[i * 4 + 2] = cel_mats[k][2];
                }
                c[i * 4 + 3] = 255;
            }
        }
}

/* An original arrangement: P2's island with its buildings, P1's carrier,
 * jet and hovercraft offshore, a P2 freighter at the pier */
static void BuildScene(void)
{
    float h;

    nobj = 0;
    Add(M_ISLE, 1, 0.0f, 0.0f, 0.0f, 0.0f, 1);
    h = IsleHeight(-40.0f, 30.0f);
    Add(M_AIRSTRIP, 1, -40.0f, h, 30.0f, 20.0f, 1);
    h = IsleHeight(60.0f, -60.0f);
    Add(M_TOWER, 1, 60.0f, h, -60.0f, 200.0f, 1);
    h = IsleHeight(20.0f, -110.0f);
    Add(M_RADAR, 1, 20.0f, h, -110.0f, 0.0f, 1);
    h = IsleHeight(120.0f, 40.0f);
    Add(M_CANNON, 1, 120.0f, h, 40.0f, 90.0f, 1);
    h = IsleHeight(230.0f, 150.0f);
    Add(M_HARBOUR, 1, 230.0f, h, 150.0f, 50.0f, 1);
    Add(M_FREIGHTER, 1, 275.0f, 0.0f, 215.0f, 140.0f, 1);
    Add(M_BS1, 0, 520.0f, 0.0f, -260.0f, 300.0f, 1);
    Add(M_HOVER, 0, 330.0f, 0.0f, -120.0f, 250.0f, 1);
    Add(M_JET, 0, 520.0f, 60.0f, -260.0f, 0.0f, 1);     /* circles the carrier (Animate) */
}

static void Animate(float t)
{
    struct Obj *o;
    int i;

    for (i = 0; i < nobj; i++)
    {
        o = &objs[i];
        if (o->model == M_JET)
        {
            o->x = 520.0f + 260.0f * (float) sin(t * 0.35);
            o->z = -260.0f + 260.0f * (float) cos(t * 0.35);
            o->yaw = (float) (t * 0.35 * 57.29578) + 90.0f;
        }
        else if (o->model == M_HOVER)
        {
            o->x = 330.0f + 60.0f * (float) sin(t * 0.2);
            o->z = -120.0f + 60.0f * (float) cos(t * 0.2);
            o->yaw = (float) (t * 0.2 * 57.29578) + 90.0f;
        }
    }
}

/* --- the shaders ------------------------------------------------------------ */

static GLuint prog[2];              /* cel, outline */
static GLuint fs;
static GLuint ramp;
static const GLfloat fogcol[4] = { 0.62f, 0.72f, 0.80f, 1.0f };
#define FOG_START 500.0f
#define FOG_END   2400.0f

static int SetupShaders(void)
{
    static const GLfloat ink[4] = { 0.05f, 0.05f, 0.08f, 1.0f };
    GLfloat fogp[4];

    r2sGenProgramsARB(2, prog);
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[0]);
    r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, sizeof(vp_cel), (APTR) vp_cel);
    if (glGetError() != GL_NO_ERROR)
    {
        Printf("GLCel: cel.vp refused: %s\n", (LONG) r2sGetProgramErrorStringARB());
        return 0;
    }
    fogp[0] = 1.0f / (FOG_END - FOG_START);
    fogp[1] = FOG_END / (FOG_END - FOG_START);
    fogp[2] = fogp[3] = 0.0f;
    r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 1, fogp);
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[1]);
    r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, sizeof(vp_outline), (APTR) vp_outline);
    if (glGetError() != GL_NO_ERROR)
    {
        Printf("GLCel: outline.vp refused: %s\n", (LONG) r2sGetProgramErrorStringARB());
        return 0;
    }
    r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 1, ink);

    /* ramp x colour, then towards the fog colour by the colour's alpha */
    fs = r2sGenFragmentShadersATI(1);
    r2sBindFragmentShaderATI(fs);
    r2sBeginFragmentShaderATI();
    r2sSampleMapATI(GL_REG_0_ATI, GL_TEXTURE0_ARB, GL_SWIZZLE_STR_ATI);
    r2sColorFragmentOp2ATI(GL_MUL_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE,
                           GL_REG_0_ATI, GL_NONE, GL_NONE, GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
    r2sColorFragmentOp3ATI(GL_LERP_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE,
                           GL_PRIMARY_COLOR_ARB, GL_ALPHA, GL_NONE, GL_REG_0_ATI, GL_NONE, GL_NONE,
                           GL_CON_0_ATI, GL_NONE, GL_NONE);
    r2sAlphaFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_ONE, GL_NONE, GL_NONE);
    r2sSetFragmentShaderConstantATI(GL_CON_0_ATI, fogcol);
    r2sEndFragmentShaderATI();
    if (glGetError() != GL_NO_ERROR)
    {
        PutStr("GLCel: the fragment shader was refused\n");
        return 0;
    }
    return 1;
}

/* the ramp: four hard bands of light across s = N.L * 0.5 + 0.5 */
static void SetupRamp(void)
{
    static UBYTE tex[16 * 4 * 4];
    int i, y;
    UBYTE v;

    for (i = 0; i < 16; i++)
    {
        v = (i < 7) ? 92 : (i < 10) ? 150 : (i < 13) ? 210 : 255;
        for (y = 0; y < 4; y++)
        {
            tex[(y * 16 + i) * 4 + 0] = v;
            tex[(y * 16 + i) * 4 + 1] = v;
            tex[(y * 16 + i) * 4 + 2] = v;
            tex[(y * 16 + i) * 4 + 3] = 255;
        }
    }
    glGenTextures(1, &ramp);
    glBindTexture(GL_TEXTURE_2D, ramp);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
}

/* --- drawing ------------------------------------------------------------------ */

static ULONG tris;                  /* drawn this frame */
static int lockarrays = 1;          /* NOLOCK: 0 */

static void Place(const struct Obj *o)
{
    glTranslatef(o->x, o->y, o->z);
    glRotatef(-o->yaw, 0.0f, 1.0f, 0.0f);   /* clockwise from above (Archipel's headings) */
}

static void DrawObj(const struct Obj *o, int shell)
{
    const struct Model *m;

    m = &models[o->model];
    glPushMatrix();
    Place(o);
    glVertexPointer(3, GL_FLOAT, 0, (GLvoid *) m->pos);
    glNormalPointer(GL_FLOAT, 0, (GLvoid *) (shell ? m->avg : m->nrm));
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, colours[o->model][o->side]);
    if (lockarrays)
        glLockArraysEXT(0, (GLsizei) m->n);
    glDrawArrays(GL_TRIANGLES, 0, m->n);
    if (lockarrays)
        glUnlockArraysEXT();
    glPopMatrix();
    tris += m->n / 3;
}

/* the sea at y = 0, its normal up: a grid of 600 m tiles -- cel.vp's fog is
 * per vertex, and one big quad with its corners beyond the fog's end came out
 * all fog colour (GLCelNull, 2026-12-04) */
#define SEA_HALF 3600.0f
#define SEA_STEP 600.0f
static void Sea(void)
{
    float x, z;

    glColor4ub(0x1c, 0x4f, 0x8c, 255);
    glNormal3f(0.0f, 1.0f, 0.0f);
    for (z = -SEA_HALF; z < SEA_HALF; z += SEA_STEP)
    {
        glBegin(GL_TRIANGLE_STRIP);
        for (x = -SEA_HALF; x <= SEA_HALF; x += SEA_STEP)
        {
            glVertex3f(x, 0.0f, z);         /* this order faces up (counter-clockwise from above) */
            glVertex3f(x, 0.0f, z + SEA_STEP);
            tris += 2;
        }
        glEnd();
        tris -= 2;
    }
}

static float camx, camy, camz;

static void Camera(float t)
{
    float a;

    a = t * 0.08f;
    camx = 260.0f + 980.0f * (float) sin(a);
    camz = -40.0f + 980.0f * (float) cos(a);
    camy = 260.0f;
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    gluLookAt(camx, camy, camz, 260.0f, 30.0f, -40.0f, 0.0f, 1.0f, 0.0f);
}

/* the light's direction towards it in eye space (the view matrix's rotation) */
static void LightDir(GLfloat *out)
{
    GLfloat m[16];
    static const GLfloat lw[3] = { -0.45f, 0.80f, 0.40f };     /* world: from the upper west-north */
    float l;
    int i;

    glGetFloatv(GL_MODELVIEW_MATRIX, m);
    for (i = 0; i < 3; i++)
        out[i] = m[i] * lw[0] + m[4 + i] * lw[1] + m[8 + i] * lw[2];
    l = (float) sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
    for (i = 0; i < 3; i++)
        out[i] /= l;
    out[3] = 0.0f;
}

static int shaders;                 /* r200shaders runs it */
static int inks = 1;
static float ink_px = 1.5f;

static void Frame(float t)
{
    GLfloat ld[4], wv[4];
    float dx, dy, dz, d;
    int i;

    tris = 0;
    glClearColor(fogcol[0], fogcol[1], fogcol[2], 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Camera(t);
    Animate(t);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    if (shaders)
    {
        LightDir(ld);
        r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[0]);
        r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 0, ld);
        r2sEnable(GL_VERTEX_PROGRAM_ARB);
        glBindTexture(GL_TEXTURE_2D, ramp);
        glEnable(GL_TEXTURE_2D);
        r2sBindFragmentShaderATI(fs);
        r2sEnable(GL_FRAGMENT_SHADER_ATI);
    }
    Sea();
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    for (i = 0; i < nobj; i++)
        DrawObj(&objs[i], 0);
    if (shaders)
    {
        r2sDisable(GL_FRAGMENT_SHADER_ATI);
        glDisable(GL_TEXTURE_2D);
        if (inks)
        {
            /* the shells: front faces culled; a width of about ink_px pixels
             * at the object's distance (60 degrees across 480 lines) */
            r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[1]);
            glCullFace(GL_FRONT);
            glDisableClientState(GL_COLOR_ARRAY);
            for (i = 0; i < nobj; i++)
                if (objs[i].ink)
                {
                    dx = objs[i].x - camx;
                    dy = objs[i].y - camy;
                    dz = objs[i].z - camz;
                    d = (float) sqrt(dx * dx + dy * dy + dz * dz);
                    wv[0] = d * ink_px * 1.1547f / (float) H;     /* 2 tan 30 = 1.1547 */
                    wv[1] = wv[2] = wv[3] = 0.0f;
                    r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 0, wv);
                    DrawObj(&objs[i], 1);
                }
            glEnableClientState(GL_COLOR_ARRAY);
            glCullFace(GL_BACK);
        }
        r2sDisable(GL_VERTEX_PROGRAM_ARB);
    }
}

/* the fixed function's version: flat light from one sun, fog, no ink */
static void SetupFixed(void)
{
    static const GLfloat amb[4] = { 0.40f, 0.40f, 0.42f, 1.0f };
    static const GLfloat dif[4] = { 0.75f, 0.75f, 0.72f, 1.0f };

    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glLightfv(GL_LIGHT0, GL_AMBIENT, amb);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    glEnable(GL_COLOR_MATERIAL);
    glColorMaterial(GL_FRONT, GL_AMBIENT_AND_DIFFUSE);
    glShadeModel(GL_FLAT);
    glEnable(GL_FOG);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, FOG_START);
    glFogf(GL_FOG_END, FOG_END);
    glFogfv(GL_FOG_COLOR, (GLfloat *) fogcol);
}

static void FixedLight(void)
{
    static const GLfloat pos[4] = { -0.45f, 0.80f, 0.40f, 0.0f };

    glLightfv(GL_LIGHT0, GL_POSITION, (GLfloat *) pos);    /* after the camera: world space */
}

/* --- a picture of a frame ---------------------------------------------------------- */

static void Shot(const char *name)
{
    static UBYTE row[W * 4];
    static UBYTE rgb[W * 3];
    BPTR f;
    int y, x;

    f = Open((STRPTR) name, MODE_NEWFILE);
    if (f == 0)
    {
        Printf("GLCel: cannot write %s\n", (LONG) name);
        return;
    }
    FPrintf(f, "P6\n%ld %ld\n255\n", (LONG) W, (LONG) H);
    Flush(f);                       /* FPrintf buffers, Write does not: the header first */
    glFinish();
    for (y = H - 1; y >= 0; y--)
    {
        glReadPixels(0, y, W, 1, GL_RGBA, GL_UNSIGNED_BYTE, row);
        for (x = 0; x < W; x++)
        {
            rgb[x * 3 + 0] = row[x * 4 + 0];
            rgb[x * 3 + 1] = row[x * 4 + 1];
            rgb[x * 3 + 2] = row[x * 4 + 2];
        }
        Write(f, rgb, W * 3);
    }
    Close(f);
    Printf("GLCel: frame written to %s\n", (LONG) name);
}

/* --- main ---------------------------------------------------------------------------- */

static LONG Ticks(void)
{
    struct DateStamp ds;

    DateStamp(&ds);
    /* days modulo 100: a whole number of days in ticks fits a LONG */
    return (ds.ds_Days % 100) * (24L * 60 * 60 * 50) + ds.ds_Minute * 60L * 50 + ds.ds_Tick;
}

int main(void)
{
    static LONG args[7];
    struct RDArgs *rda;
    LONG seconds, shotframe, t0, t1, frames, sumtris;
    const char *shot;
    int ff, m, s;

    (void) ver;
    rda = ReadArgs((STRPTR) "SECONDS/N,SHOT/K,SHOTFRAME/N,FF/S,NOINK/S,WIDTH/N,NOLOCK/S", args, NULL);
    if (rda == NULL)
    {
        PrintFault(IoErr(), (STRPTR) "GLCel");
        return 20;
    }
    seconds = args[0] ? *(LONG *) args[0] : 20;
    shot = (const char *) args[1];
    shotframe = args[2] ? *(LONG *) args[2] : 30;
    ff = args[3] != 0;
    inks = args[4] == 0;
    if (args[5])
        ink_px = (float) *(LONG *) args[5];
    lockarrays = args[6] == 0;

    if (!MiniGLOpen())
    {
        PutStr("GLCel: no minigl.library\n");
        FreeArgs(rda);
        return 20;
    }
    if (!mglCreateContext(0, 0, W, H))
    {
        PutStr("GLCel: no context\n");
        MiniGLClose();
        FreeArgs(rda);
        return 20;
    }
    R200ShadersBase = ff ? NULL : OpenLibrary((STRPTR) R200SHADERS_NAME, R200SHADERS_VERSION);
    BuildColours();
    BuildScene();
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(60.0, (double) W / (double) H, 5.0, 3500.0);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    if (lockarrays)
        glHint(GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    shaders = 0;
    if (R200ShadersBase != NULL)
    {
        SetupRamp();
        shaders = SetupShaders();
    }
    if (shaders)
        Printf("GLCel: r200shaders (%s): banded light, %s, fog\n", (LONG) R200ShadersBase->lib_IdString,
               (LONG) (inks ? "outlines" : "no outlines"));
    else
    {
        PutStr("GLCel: the fixed function (no r200shaders.library): flat light, fog\n");
        SetupFixed();
    }
    PutStr(lockarrays ? "GLCel: locked draws\n" : "GLCel: unlocked draws (NOLOCK)\n");

    frames = 0;
    sumtris = 0;
    t0 = Ticks();
    t1 = t0;
    while (t1 - t0 < seconds * 50)
    {
        if (!shaders)
        {
            Camera((float) frames / 25.0f);
            FixedLight();
        }
        Frame((float) frames / 25.0f);      /* the scene's time: 25 steps a second of animation */
        sumtris += (LONG) tris;
        if (shot != NULL && frames == shotframe)
            Shot(shot);
        mglSwitchDisplay();
        frames++;
        t1 = Ticks();
        if (SetSignal(0, 0) & SIGBREAKF_CTRL_C)
            break;
    }
    if (t1 > t0)
        Printf("GLCel: %ld frames in %ld.%02ld s = %ld.%ld fps, %ld triangles a frame (incl. outlines)\n",
               frames, (t1 - t0) / 50, ((t1 - t0) % 50) * 2, frames * 500 / (t1 - t0) / 10,
               frames * 500 / (t1 - t0) % 10, frames ? sumtris / frames : 0);
    Printf("GLCel: GL error 0x%04lx at the end\n", (LONG) glGetError());

    if (shaders)
    {
        r2sDeleteProgramsARB(2, prog);
        r2sDeleteFragmentShaderATI(fs);
    }
    if (R200ShadersBase != NULL)
        CloseLibrary(R200ShadersBase);
    for (m = 0; m < M_COUNT; m++)
        for (s = 0; s < 2; s++)
            if (colours[m][s] != NULL)
                FreeVec(colours[m][s]);
    mglDeleteContext();
    MiniGLClose();
    FreeArgs(rda);
    return 0;
}
