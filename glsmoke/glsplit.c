/*
 * GLSplit -- big locked draws in pieces on the card (2026-12-04,
 * src/core/arraysplit.c): a lit terrain of GRID x GRID vertices (180: 32,400,
 * 907 KB of vertices, the stream holds 512 KB) drawn from ONE lock every
 * frame. Up to RadeonGL 0.60 such a lock went vertex by vertex; since the
 * split its draws go as pieces the fast way.
 *
 *   GLSplit [SECONDS n] [GRID n] [STRIPS] [STATIC] [NOLOCK] [SHOT file] [SHOTFRAME n]
 *
 * TRIS (default): one glDrawElements(GL_TRIANGLES) of every triangle --
 * more than 65,535 indices, which the fast path never took whole either.
 * STRIPS: a glDrawElements(GL_TRIANGLE_STRIP) a row, all in the one lock.
 * STATIC: GL_RGL_STATIC_ARRAYS_HINT and GL_RGL_STATIC_INDICES_HINT (the
 * arrays never change: the pieces stay in the upload cache). NOLOCK: the
 * same draws without the lock, vertex by vertex. Prints frames, fps and
 * triangles a second; the library's log has the pieces. SHOT writes frame
 * SHOTFRAME (default 30) as a PPM. GCC only (the MiniGL SDK's library).
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/minigl.h>
#include <math.h>

static const char ver[] = "$VER: GLSplit 0.1 (04.12.2026)";

#ifndef GL_RGL_STATIC_ARRAYS_HINT
#define GL_RGL_STATIC_ARRAYS_HINT 0x52474c01UL
#endif
#ifndef GL_RGL_STATIC_INDICES_HINT
#define GL_RGL_STATIC_INDICES_HINT 0x52474c02UL
#endif

#define W 640
#define H 480

static LONG grid;
static float *pos, *nrm;
static UBYTE *col;
static UWORD *idx;
static LONG nidx;

static LONG Ticks(void)
{
    struct DateStamp ds;

    DateStamp(&ds);
    return (ds.ds_Days % 100) * (24L * 60 * 60 * 50) + ds.ds_Minute * 60L * 50 + ds.ds_Tick;
}

static float Height(LONG x, LONG z)
{
    float fx, fz;

    fx = (float) x / (float) grid;
    fz = (float) z / (float) grid;
    return 40.0f * (float) sin(fx * 9.0f) * (float) cos(fz * 7.0f)
         + 25.0f * (float) sin((fx + fz) * 17.0f);
}

/* the terrain: positions 0..1000 across, normals from the neighbours,
 * colours by height (water, sand, grass, rock) */
static void Build(LONG strips)
{
    LONG x, z, i, n;
    float h, dx, dz, l;

    for (z = 0; z < grid; z++)
        for (x = 0; x < grid; x++)
        {
            i = z * grid + x;
            h = Height(x, z);
            pos[i * 3 + 0] = (float) x * 1000.0f / (float) grid - 500.0f;
            pos[i * 3 + 1] = h;
            pos[i * 3 + 2] = (float) z * 1000.0f / (float) grid - 500.0f;
            dx = Height(x + 1, z) - Height(x - 1, z);
            dz = Height(x, z + 1) - Height(x, z - 1);
            l = (float) sqrt(dx * dx + 4.0f * (1000.0f / (float) grid) * (1000.0f / (float) grid) + dz * dz);
            nrm[i * 3 + 0] = -dx / l;
            nrm[i * 3 + 1] = 2.0f * (1000.0f / (float) grid) / l;
            nrm[i * 3 + 2] = -dz / l;
            col[i * 4 + 0] = (UBYTE) (h < -20.0f ? 30 : h < -10.0f ? 210 : h < 30.0f ? 70 : 150);
            col[i * 4 + 1] = (UBYTE) (h < -20.0f ? 80 : h < -10.0f ? 190 : h < 30.0f ? 150 : 140);
            col[i * 4 + 2] = (UBYTE) (h < -20.0f ? 170 : h < -10.0f ? 120 : h < 30.0f ? 50 : 130);
            col[i * 4 + 3] = 255;
        }
    n = 0;
    if (strips)
        for (z = 0; z + 1 < grid; z++)
            for (x = 0; x < grid; x++)
            {
                idx[n++] = (UWORD) (z * grid + x);         /* the list's winding */
                idx[n++] = (UWORD) ((z + 1) * grid + x);
            }
    else
        for (z = 0; z + 1 < grid; z++)
            for (x = 0; x + 1 < grid; x++)
            {
                idx[n++] = (UWORD) (z * grid + x);
                idx[n++] = (UWORD) ((z + 1) * grid + x);
                idx[n++] = (UWORD) (z * grid + x + 1);
                idx[n++] = (UWORD) (z * grid + x + 1);
                idx[n++] = (UWORD) ((z + 1) * grid + x);
                idx[n++] = (UWORD) ((z + 1) * grid + x + 1);
            }
    nidx = n;
}

static void Shot(const char *name)
{
    static UBYTE row[W * 4];
    static UBYTE rgb[W * 3];
    BPTR f;
    int y, x;

    f = Open((STRPTR) name, MODE_NEWFILE);
    if (f == 0)
    {
        Printf("GLSplit: cannot write %s\n", (LONG) name);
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
    Printf("GLSplit: frame written to %s\n", (LONG) name);
}

static void Frame(LONG f, LONG strips, LONG lock)
{
    static const GLfloat light[4] = { -0.4f, 0.8f, 0.45f, 0.0f };
    LONG z;

    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    gluLookAt(0.0, 420.0, 760.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0);
    glLightfv(GL_LIGHT0, GL_POSITION, light);
    glRotatef((float) f * 0.6f, 0.0f, 1.0f, 0.0f);
    if (lock)
        glLockArraysEXT(0, grid * grid);
    if (strips)
        for (z = 0; z + 1 < grid; z++)
            glDrawElements(GL_TRIANGLE_STRIP, 2 * grid, GL_UNSIGNED_SHORT, idx + z * 2 * grid);
    else
        glDrawElements(GL_TRIANGLES, nidx, GL_UNSIGNED_SHORT, idx);
    if (lock)
        glUnlockArraysEXT();
}

int main(int argc, char **argv)
{
    struct RDArgs *rda;
    LONG args[7];
    LONG seconds, strips, stat, lock, shotframe, frames, t0, t1;
    const char *shot;
    GLenum err;
    int lib, ctx;

    (void) argv;
    if (argc == 0)
        return RETURN_FAIL;
    args[0] = args[1] = args[2] = args[3] = args[4] = args[5] = args[6] = 0;
    rda = ReadArgs((CONST_STRPTR) "SECONDS/N,GRID/N,STRIPS/S,STATIC/S,NOLOCK/S,SHOT/K,SHOTFRAME/N",
                   args, NULL);
    if (rda == NULL)
    {
        PrintFault(IoErr(), "GLSplit");
        return RETURN_ERROR;
    }
    seconds = args[0] ? *(LONG *) args[0] : 20;
    grid = args[1] ? *(LONG *) args[1] : 180;
    if (grid < 8)
        grid = 8;
    if (grid > 255)
        grid = 255;                 /* 16-bit indices */
    strips = args[2] != 0;
    stat = args[3] != 0;
    lock = args[4] == 0;
    shot = (const char *) args[5];
    shotframe = args[6] ? *(LONG *) args[6] : 30;
    lib = ctx = 0;
    err = GL_NO_ERROR;
    pos = (float *) AllocVec(grid * grid * 3 * sizeof(float), MEMF_ANY);
    nrm = (float *) AllocVec(grid * grid * 3 * sizeof(float), MEMF_ANY);
    col = (UBYTE *) AllocVec(grid * grid * 4, MEMF_ANY);
    idx = (UWORD *) AllocVec((grid - 1) * (grid - 1) * 6 * sizeof(UWORD) + 2 * grid * grid * sizeof(UWORD),
                             MEMF_ANY);
    if (pos == NULL || nrm == NULL || col == NULL || idx == NULL)
    {
        PutStr("GLSplit: no memory for the terrain\n");
        goto out;
    }
    Build(strips);
    Printf("%s: %ld x %ld vertices (%ld KB with normals and colours), %s, %ld indices%s%s\n",
           (LONG) (ver + 6), grid, grid, grid * grid * 28 / 1024,
           (LONG) (strips ? "a strip a row" : "one triangle list"), nidx,
           (LONG) (stat ? ", static hints" : ""), (LONG) (lock ? ", one lock" : ", NOLOCK"));
    if (!MiniGLOpen())
    {
        PutStr("GLSplit: minigl.library missing\n");
        goto out;
    }
    lib = 1;
    mglChoosePixelDepth(16);
    if (!mglCreateContext(0, 0, W, H))
    {
        PutStr("GLSplit: no context\n");
        goto out;
    }
    ctx = 1;
    mglEnableSync(GL_FALSE);
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(55.0, (double) W / (double) H, 10.0, 3000.0);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);
    glColorMaterial(GL_FRONT, GL_AMBIENT_AND_DIFFUSE);
    glClearColor(0.55f, 0.68f, 0.85f, 1.0f);
    glVertexPointer(3, GL_FLOAT, 0, pos);
    glNormalPointer(GL_FLOAT, 0, nrm);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    if (stat)
    {
        glHint(GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
        glHint(GL_RGL_STATIC_INDICES_HINT, GL_NICEST);
    }

    frames = 0;
    t0 = Ticks();
    t1 = t0;
    while (t1 - t0 < seconds * 50)
    {
        Frame(frames, strips, lock);
        if (shot != NULL && frames == shotframe)
            Shot(shot);
        mglSwitchDisplay();
        frames++;
        t1 = Ticks();
        if (SetSignal(0, 0) & SIGBREAKF_CTRL_C)
            break;
    }
    if (t1 > t0)
        Printf("GLSplit: %ld frames in %ld.%02ld s = %ld.%ld fps, %ld triangles a frame, %ld a second\n",
               frames, (t1 - t0) / 50, ((t1 - t0) % 50) * 2, frames * 500 / (t1 - t0) / 10,
               frames * 500 / (t1 - t0) % 10, (grid - 1) * (grid - 1) * 2,
               (grid - 1) * (grid - 1) * 2 * frames * 50 / (t1 - t0));
    err = glGetError();
    Printf("GLSplit: GL error 0x%04lx at the end\n", (ULONG) err);

out:
    if (ctx)
        mglDeleteContext();
    if (lib)
        MiniGLClose();
    if (idx != NULL)
        FreeVec(idx);
    if (col != NULL)
        FreeVec(col);
    if (nrm != NULL)
        FreeVec(nrm);
    if (pos != NULL)
        FreeVec(pos);
    FreeArgs(rda);
    return (ctx && err == GL_NO_ERROR) ? RETURN_OK : RETURN_ERROR;
}
