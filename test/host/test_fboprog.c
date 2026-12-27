/*
 * test_fboprog.c -- vertex programs and fragment shaders drawing into a
 * framebuffer object (src/core/core31.c, 2026-12-27), driven as the
 * library's glBegin drives it (lib/rgltable.c X31_GLBegin): the picture
 * r200sim makes of the texture, against the fixed function's draws of the
 * same calls and against pixels worked out by hand.
 *
 * The bug it was written for (GLYuv on the card, RadeonGL 0.76): a
 * program's draw with the whole state due -- the first one of a context, or
 * after a present, a rebase, a glBindFramebufferEXT -- went out as the
 * window's draws do, upside down in the texture, with the window's scissor
 * box and front face and with a depth test where no depth is attached.
 *
 *   first       the first draw after everything that asks for the whole state
 *   state       viewports, scissor boxes, front faces and culling, no depth
 *   changes     a second draw, client changes between draws
 *   window      the window again afterwards
 *   refused     a program that is not valid: one error, nothing sent or lost
 *   inbegin     Core31_Prep inside glBegin / glEnd writes nothing
 *   z24         a context with a Z24S8 buffer
 *   tall        2048 rows
 *   room        the command buffer ending at every place in the draw, its
 *               frame dropped or the state forgotten there
 *   clearroom   the same in a glClear
 *   stream      the stream has a window draw's structure, only values differ
 *   clear       glClear as the first call
 *   quadrics    gluSphere, gluCylinder and gluDisk: compat.c's own glBegins
 *               (display lists: test_fbolist.c)
 *
 * Culled pictures are held to GL's rule, as the others are (2026-12-27).
 * Before, they were compared with the fixed function's only, and a note here
 * said the simulator could not tell: it could, and was right (GLV31 on the
 * card). The TCL culls ahead of the viewport, so its front face is GL's own
 * in a framebuffer object, too; the setup engine's is the other one.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "testkit.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "r200reg.h"
#include "r2pvs.h"
#include "r2check.h"
#include "fshader.h"
#include "r200sim.h"
#include "vaprule.h"

#define W_          320
#define H_          240
#define F_          64              /* the framebuffer's texture: 64 x 64 */
#define FBTEX       40
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00200000UL
#define SCREEN_GPU  0x00300000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00400000UL
#define VRAM_SIZE   0x01000000UL
#define NONE        0xffffffffUL

/* what draws */
#define FF          0
#define FS          1               /* a fragment shader */
#define VP          2               /* a vertex program */
#define BOTH        3
static const char *const kind_name[4] = { "fixed", "shader", "program", "both" };

static ULONG stream[200000];
static ULONG *vram;
static struct Core core;
static struct R2Cs cs;
static struct Sim sim;
static struct CoreVProg prog;
static struct CoreFShader fs;
static ULONG fbtex_gpu;

static APTR HostAlloc(APTR env, ULONG size) { (void) env; return calloc(1, size); }
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; free(mem); }
static LONG HostIdle(APTR env) { (void) env; return 0; }

/* --- the program and the shader -------------------------------------------------- */

#define SRC(i, x, y, z, w, cls) \
    ((ULONG) R2PVS_MAKE_SRC(i, R2PVS_SEL_##x, R2PVS_SEL_##y, R2PVS_SEL_##z, R2PVS_SEL_##w, \
                            R2PVS_IN_CLASS_##cls, 0))
#define ATTR(i)     SRC(i, X, Y, Z, W, ATTR)
#define PARAM(i)    SRC(i, X, Y, Z, W, PARAM)
#define DST(cls, idx, mask) ((ULONG) R2PVS_MAKE_OP(0, R2PVS_OUT_CLASS_##cls, idx, mask))

static unsigned char blob[1024];

static ULONG Put32(ULONG at, ULONG v)
{
    blob[at + 0] = (unsigned char) (v >> 24);
    blob[at + 1] = (unsigned char) (v >> 16);
    blob[at + 2] = (unsigned char) (v >> 8);
    blob[at + 3] = (unsigned char) v;
    return at + 4;
}

/* An RVP blob (r2pvs.h): the position through the MVP, the colour passed on */
static void LoadProg(void)
{
    static const ULONG mask[4] = { R2PVS_OUT_WRITE_X, R2PVS_OUT_WRITE_Y, R2PVS_OUT_WRITE_Z, R2PVS_OUT_WRITE_W };
    const char *why;
    ULONG at, i, s;

    memset(blob, 0, sizeof(blob));
    at = Put32(0, RVP_MAGIC);
    at = Put32(at, ((ULONG) RVP_VERSION << 16) | RVP_HDR_SIZE);
    at = Put32(at, (5UL << 16) | 4);            /* instructions, parameters */
    at = Put32(at, (3UL << 16) | 4);            /* POS_END, bindings */
    at = Put32(at, 0);
    at = Put32(at, RVP_IN_POS | RVP_IN_COLOR0);
    at = Put32(at, RVP_OUT_POS | RVP_OUT_COLOR0);
    at = Put32(at, 0);
    at = RVP_HDR_SIZE;
    for (i = 0; i < 4; i++)
    {
        s = ATTR(R2PVS_IN_POS);
        at = Put32(at, DST(POS, 0, mask[i]) | R2PVS_OP_DOT);
        at = Put32(at, PARAM(i));
        at = Put32(at, s);
        at = Put32(at, (ULONG) R2PVS_UNUSED(s));
    }
    s = ATTR(R2PVS_IN_COLOR0);
    at = Put32(at, DST(COLOR, 0, R2PVS_OUT_WRITE_ALL) | R2PVS_OP_ADD);
    at = Put32(at, s);
    at = Put32(at, (ULONG) R2PVS_ZERO(s));
    at = Put32(at, (ULONG) R2PVS_UNUSED(R2PVS_ZERO(s)));
    for (i = 0; i < 4; i++)
    {
        at = Put32(at, (i << 16) | RVP_BIND_MATRIX);
        at = Put32(at, ((ULONG) RVP_MTX_MVP << 16) | i);
    }
    memset(&prog, 0, sizeof(prog));
    CHECK_INT(VProg_Load(&prog, blob, at, &why), 0);
}

/* REG_0 = the primary colour */
static void LoadShader(void)
{
    struct CoreFSArg a;

    a.index = GL_PRIMARY_COLOR;
    a.rep = GL_NONE;
    a.mod = 0;
    FShader_Init(&fs);
    CHECK_INT(FShader_Begin(&fs), 0);
    CHECK_INT(FShader_ColorOp(&fs, R2AFS_GL_MOV_ATI, R2AFS_GL_REG_0_ATI, GL_NONE, 0, 1, &a), 0);
    CHECK_INT(FShader_AlphaOp(&fs, R2AFS_GL_MOV_ATI, R2AFS_GL_REG_0_ATI, 0, 1, &a), 0);
    CHECK_INT(FShader_End(&fs), 0);
}

static void Use(ULONG kind)
{
    if (kind & VP)
    {
        VProg_Bind(&core, &prog);
        VProg_Enable(&core, 1);
    }
    if (kind & FS)
    {
        VProg_FsBind(&core, &fs);
        VProg_FsEnable(&core, 1);
    }
    CHECK_INT(VProg_Active(&core), kind != FF);
}

static void Unuse(void)
{
    if (core.vp == NULL)
        return;
    VProg_Enable(&core, 0);
    VProg_FsEnable(&core, 0);
}

/* --- the core -------------------------------------------------------------------- */

static void Ortho(double w, double h)
{
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Ortho(&core, 0.0, w, 0.0, h, -1.0, 1.0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
}

/* A context with the texture made and nothing drawn: the whole state due */
static void FreshSize(ULONG tw, ULONG th)
{
    struct CoreTarget t;
    struct CoreEnv e;

    VProg_Free(&core);
    Core31_Free(&core);
    Core_Free(&core);
    memset(&core, 0, sizeof(core));
    memset(vram, 0, VRAM_SIZE);
    R2Cs_InitBuffer(&cs, stream, sizeof(stream) / 4, 1);
    t.width = W_;
    t.height = H_;
    t.color_gpu = COLOR_GPU;
    t.color_pitch = W_;
    t.color_format = R_COLOR_FORMAT_RGB565;
    t.depth_gpu = DEPTH_GPU;
    t.depth_pitch = W_;
    e.alloc = HostAlloc;
    e.alloc_raw = NULL;
    e.free = HostFree;
    e.wait_idle = HostIdle;
    e.env = NULL;
    CHECK_INT(Core_Init(&core, &cs, &e, &t, TEX_GPU, vram + TEX_GPU / 4, TEX_SIZE), GL_NO_ERROR);
    Core_Enable(&core, GL_DITHER, 0);
    Core_BindTexture(&core, GL_TEXTURE_2D, FBTEX);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, (LONG) tw, (LONG) th, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    Core_BindTexture(&core, GL_TEXTURE_2D, 0);
    fbtex_gpu = core.tex[FBTEX]->gpu;
    Core_Viewport(&core, 0, 0, F_, F_);
    Ortho((double) F_, (double) F_);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

static void Fresh(void)
{
    FreshSize(F_, F_);
}

/* glBindFramebufferEXT: without a depth attachment, or with one */
static void On(ULONG depth)
{
    ULONG zoff;

    zoff = depth ? Heap_Alloc(&core, F_ * F_ * 2, 4096) : NONE;
    CHECK_INT(Core31_FboOn(&core, FBTEX, 0, zoff, depth ? F_ : 0), GL_NO_ERROR);
}

static void Present(void)
{
    struct CoreScreen scr;

    scr.gpu = SCREEN_GPU;
    scr.pitch = 512;
    scr.format = R_COLOR_FORMAT_RGB565;
    scr.width = 512;
    scr.height = 256;
    VProg_Quiet(&core, 1);                  /* as the library's hooks (rgltable.c, rgl31.c) */
    Core_Present(&core, &scr, 0, 0);
    VProg_Quiet(&core, 0);
}

/* what X31_GLBegin does before the core's glBegin (V31_Prep, then the VP
 * group's hook), and glEnd's V31_Post; 1: the draw is refused */
static ULONG Prep(void)
{
    if (Core31_Active(&core))
        (void) Core31_Prep(&core);
    return VProg_Enabled(&core) ? VProg_Prepare(&core) : 0;
}

static void Post(void)
{
    Core31_Post(&core);
}

static void Quad(LONG x0, LONG y0, LONG x1, LONG y1, float z, ULONG ccw)
{
    float a, b, c, d;

    a = (float) x0;
    b = (float) y0;
    c = (float) x1;
    d = (float) y1;
    Core_Vertex3f(&core, a, b, z);
    if (ccw)
        Core_Vertex3f(&core, c, b, z);
    else
        Core_Vertex3f(&core, a, d, z);
    Core_Vertex3f(&core, c, d, z);
    if (ccw)
        Core_Vertex3f(&core, a, d, z);
    else
        Core_Vertex3f(&core, c, b, z);
}

/* The picture, one draw: red low on the left (drawn counterclockwise),
 * green higher on the right (clockwise), a blue strip near the top */
static void Vertices(void)
{
    Core_Begin(&core, GL_QUADS);
    Core_Color4ub(&core, 255, 0, 0, 255);
    Quad(4, 6, 28, 22, 0.0f, 1);
    Core_Color4ub(&core, 0, 255, 0, 255);
    Quad(34, 28, 58, 50, 0.5f, 0);
    Core_Color4ub(&core, 0, 0, 255, 255);
    Quad(10, 54, 50, 60, -0.5f, 1);
    Core_End(&core);
}

static void Draw(void)
{
    if (Prep())
        return;
    Vertices();
    Post();
}

/* --- the picture ------------------------------------------------------------------ */

static void Checked(ULONG n, const char *name)
{
    struct R2ChkCfg cfg;
    struct R2ChkState st;
    struct R2ChkError err;
    LONG e;

    memset(&cfg, 0, sizeof(cfg));
    cfg.range[0].gpu = COLOR_GPU;  cfg.range[0].size = W_ * H_ * 2;
    cfg.range[0].kinds = R2K_COLOR | R2K_TEXTURE;     /* the present reads it */
    cfg.range[1].gpu = DEPTH_GPU;  cfg.range[1].size = W_ * H_ * 2; cfg.range[1].kinds = R2K_DEPTH;
    cfg.range[2].gpu = TEX_GPU;    cfg.range[2].size = TEX_SIZE;
    cfg.range[2].kinds = R2K_TEXTURE | R2K_COLOR | R2K_DEPTH;
    cfg.range[3].gpu = SCREEN_GPU; cfg.range[3].size = 512 * 256 * 2; cfg.range[3].kinds = R2K_COLOR;
    cfg.nranges = 4;
    R2Chk_Reset(&st);
    e = R2Chk_Run(&cfg, &st, stream, n, 1, 0, &err);
    if (e != R2CE_OK)
        printf("  %s: checker %s at %lu what 0x%lx value 0x%lx\n", name, R2Chk_ErrorName(e),
               (unsigned long) err.at, (unsigned long) err.what, (unsigned long) err.value);
    CHECK_INT(e, R2CE_OK);
}

/* the test asked for the whole state behind a draw of the same stream: the
 * library does so behind a flush of the buffer alone (Core_Forget,
 * Core_Rebase: lib/card.c has the engine idle before the next one starts)
 * or behind a present (VProg_Quiet) */
static ULONG by_hand;

/* the stream run on a card that has drawn nothing yet */
static void Render(const char *name)
{
    ULONG n;
    char path[128];

    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(cs.error, R2_OK);
    n = (ULONG) (cs.ptr - stream);
    memset(vram, 0, VRAM_SIZE);
    Sim_Init(&sim, vram, 0, VRAM_SIZE, 1, 1);
    Sim_Run(&sim, stream, n);
    CHECK_INT(sim.unsupported, 0);
    CHECK_INT(sim.pvs_errors, 0);
    if (!by_hand)
    {
        if (VapRule(stream, n, cs.swap, 0) != 0 && tk_fail < 40)
            printf("  %s: SE_VAP_CNTL behind a program's draw without the flush\n", name);
        CHECK_INT(VapRule(stream, n, cs.swap, 0), 0);
    }
    by_hand = 0;
    Checked(n, name);
    snprintf(path, sizeof(path), "build/host/fboprog-%s.ppm", name);
    Sim_WritePPM(&sim, path, fbtex_gpu, F_, R_COLOR_FORMAT_ARGB8888, F_, F_);
}

/* the texture at GL's x, y: its row 0 is y 0 */
static ULONG Tx(LONG x, LONG y)
{
    return Sim_Pixel(&sim, fbtex_gpu, F_, R_COLOR_FORMAT_ARGB8888, (ULONG) x, (ULONG) y);
}

static void Keep(ULONG *to)
{
    LONG x, y;

    for (y = 0; y < F_; y++)
        for (x = 0; x < F_; x++)
            to[y * F_ + x] = Tx(x, y);
}

static ULONG Differ(const ULONG *a, const ULONG *b, ULONG n)
{
    ULONG i, d;

    d = 0;
    for (i = 0; i < n; i++)
        if (a[i] != b[i])
            d++;
    return d;
}

static ULONG LitOf(const ULONG *a)
{
    ULONG i, n;

    n = 0;
    for (i = 0; i < F_ * F_; i++)
        if (a[i] != 0)
            n++;
    return n;
}

static ULONG hidden;                /* culled: 1 what is counterclockwise, 2 what is clockwise */

/* what GL culls */
static ULONG Hidden(ULONG front, ULONG cull)
{
    ULONG f, b;

    f = (front == GL_CCW) ? 1UL : 2UL;
    b = 3UL - f;
    return ((cull == GL_FRONT || cull == GL_FRONT_AND_BACK) ? f : 0UL)
         | ((cull == GL_BACK || cull == GL_FRONT_AND_BACK) ? b : 0UL);
}

/* Vertices' picture by hand, wrong pixels counted; box: drawn inside it only */
static ULONG Wrong(const ULONG *a, LONG bx0, LONG by0, LONG bx1, LONG by1)
{
    LONG x, y;
    ULONG want, n;

    n = 0;
    for (y = 0; y < F_; y++)
        for (x = 0; x < F_; x++)
        {
            want = 0;
            if (x >= 4 && x < 28 && y >= 6 && y < 22 && !(hidden & 1))
                want = 0xff0000UL;
            if (x >= 34 && x < 58 && y >= 28 && y < 50 && !(hidden & 2))
                want = 0x00ff00UL;
            if (x >= 10 && x < 50 && y >= 54 && y < 60 && !(hidden & 1))
                want = 0x0000ffUL;
            if (x < bx0 || x >= bx1 || y < by0 || y >= by1)
                want = 0;
            if (a[y * F_ + x] != want)
                n++;
        }
    return n;
}

/* the same picture mirrored in y */
static ULONG Mirrored(const ULONG *a)
{
    static ULONG m[F_ * F_];
    LONG x, y;

    for (y = 0; y < F_; y++)
        for (x = 0; x < F_; x++)
            m[y * F_ + x] = a[(F_ - 1 - y) * F_ + x];
    return Wrong(m, 0, 0, F_, F_) == 0;
}

/* The registers an upright target needs: the last draw's */
#define NREGS 14
static const ULONG upright[NREGS] = {
    R_SE_VPORT_XSCALE, R_SE_VPORT_XSCALE + 4, R_SE_VPORT_XSCALE + 8, R_SE_VPORT_XSCALE + 12,
    R_SE_VPORT_XSCALE + 16, R_SE_VPORT_XSCALE + 20, R_RE_TOP_LEFT, R_RE_WIDTH_HEIGHT, R_SE_CNTL,
    R_SE_TCL_UCP_VERT_BLEND_CTL, R_RB3D_CNTL, R_RB3D_COLOROFFSET, R_RB3D_COLORPITCH, R_RB3D_DEPTHOFFSET
};

static void KeepRegs(ULONG *to)
{
    ULONG i;

    for (i = 0; i < NREGS; i++)
    {
        to[i] = sim.reg[upright[i] / 4];
        if (to[i] == 0x80000000UL)
            to[i] = 0;                      /* a height of 0: -0.0 */
    }
}

static int verbose;                 /* an argument: every register that differs */

static ULONG RegsDiffer(const ULONG *a, const ULONG *b, const char *what)
{
    ULONG i, d;

    d = 0;
    for (i = 0; i < NREGS; i++)
        if (a[i] != b[i])
        {
            d++;
            if (tk_fail < 20 || verbose)
                printf("  %s: register 0x%04lx is 0x%08lx, the fixed function's 0x%08lx\n", what,
                       (unsigned long) upright[i], (unsigned long) a[i], (unsigned long) b[i]);
        }
    return d;
}

/* --- the tests -------------------------------------------------------------------- */

static ULONG pic[4][F_ * F_];
static ULONG regs[4][NREGS];

/* The first program draw into the texture after everything that asks for the
 * whole state, no glClear in between (a glClear sends it, and hid the bug) */
#define NCAUSE 7
static const char *const cause_name[NCAUSE] = {
    "context", "bind", "present", "rebase", "forget", "bound-present", "clear"
};

static void Cause(ULONG i, ULONG kind)
{
    switch (i)
    {
        case 0:                             /* the context's first draw */
            On(1);
            Use(kind);
            break;
        case 1:                             /* window draws, then glBindFramebufferEXT */
            Use(kind);
            Draw();
            On(1);
            break;
        case 2:                             /* a frame, its present, then the bind */
            Use(kind);
            On(1);
            Draw();
            Core31_FboOff(&core);
            Draw();
            Present();
            On(1);
            break;
        case 3:                             /* bound, the frame dropped */
            On(1);
            Use(kind);
            Draw();
            cs.ptr = stream;
            Core_Rebase(&core, TEX_GPU, COLOR_GPU + 0x2000, DEPTH_GPU + 0x2000);
            break;
        case 4:                             /* bound, another context's turn */
            On(1);
            Use(kind);
            Core_Forget(&core);
            break;
        case 5:                             /* D_INIT alone, as Core_PresentBase ends */
            On(1);
            Use(kind);
            Draw();
            core.dirty |= D_INIT;
            by_hand = 1;
            break;
        default:                            /* with a glClear: right before the fix too */
            On(1);
            Use(kind);
            VProg_Quiet(&core, 1);
            Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            VProg_Quiet(&core, 0);
            break;
    }
}

static void test_first(void)
{
    ULONG i, kind;
    char name[64];

    for (i = 0; i < NCAUSE; i++)
        for (kind = 0; kind < 4; kind++)
        {
            Fresh();
            Cause(i, kind);
            CHECK(i == 6 || (core.dirty & D_INIT));
            Draw();
            snprintf(name, sizeof(name), "first-%s-%s", cause_name[i], kind_name[kind]);
            Render(name);
            Keep(pic[kind]);
            KeepRegs(regs[kind]);
            if (Wrong(pic[kind], 0, 0, F_, F_) != 0)
                printf("  %s: %lu pixels wrong%s\n", name, (unsigned long) Wrong(pic[kind], 0, 0, F_, F_),
                       Mirrored(pic[kind]) ? ", the picture upside down" : "");
            CHECK_INT(Wrong(pic[kind], 0, 0, F_, F_), 0);
            CHECK_INT(RegsDiffer(regs[kind], regs[FF], name), 0);
        }
}

/* Every value the target's direction reaches, as the state's only draw */
struct State
{
    LONG vx, vy, vw, vh;
    LONG scissor, sx, sy, sw, sh;
    ULONG front, cull;                      /* cull 0: GL_CULL_FACE off */
    ULONG depth;                            /* 0: none attached; 1: attached */
    ULONG test;                             /* GL_DEPTH_TEST */
};

static const struct State states[] = {
    { 0, 0, 64, 64, 0, 0, 0, 0, 0, GL_CCW, 0, 1, 0 },
    { 8, 4, 40, 24, 0, 0, 0, 0, 0, GL_CCW, 0, 1, 0 },           /* a viewport low in it */
    { -6, -10, 80, 90, 0, 0, 0, 0, 0, GL_CCW, 0, 1, 0 },        /* past every side */
    { 3, 5, 31, 33, 0, 0, 0, 0, 0, GL_CCW, 0, 1, 0 },           /* odd sizes */
    { 0, 0, 0, 0, 0, 0, 0, 0, 0, GL_CCW, 0, 1, 0 },             /* empty */
    { 0, 0, 64, 64, 1, 8, 10, 30, 40, GL_CCW, 0, 1, 0 },        /* a scissor box inside */
    { 0, 0, 64, 64, 1, -5, -7, 25, 19, GL_CCW, 0, 1, 0 },       /* clamped low and left */
    { 0, 0, 64, 64, 1, 20, 40, 100, 100, GL_CCW, 0, 1, 0 },     /* clamped high and right */
    { 0, 0, 64, 64, 1, -9, -9, 200, 200, GL_CCW, 0, 1, 0 },     /* all of it */
    { 0, 0, 64, 64, 1, 0, 0, 0, 0, GL_CCW, 0, 1, 0 },           /* empty boxes, inside and out */
    { 0, 0, 64, 64, 1, 20, 12, 0, 20, GL_CCW, 0, 1, 0 },
    { 0, 0, 64, 64, 1, 10, 12, 20, 0, GL_CCW, 0, 1, 0 },
    { 0, 0, 64, 64, 1, 70, 10, 20, 20, GL_CCW, 0, 1, 0 },
    { 0, 0, 64, 64, 1, 10, 70, 20, 20, GL_CCW, 0, 1, 0 },
    { 0, 0, 64, 64, 1, 10, -30, 20, 20, GL_CCW, 0, 1, 0 },
    { 0, 0, 64, 64, 1, 0, 0, 64, 1, GL_CCW, 0, 1, 0 },          /* one row, the lowest */
    { 0, 0, 64, 64, 1, 0, 63, 64, 1, GL_CCW, 0, 1, 0 },         /* ... the highest */
    { 0, 0, 64, 64, 0, 0, 0, 0, 0, GL_CW, 0, 1, 0 },
    { 0, 0, 64, 64, 0, 0, 0, 0, 0, GL_CCW, GL_BACK, 1, 0 },
    { 0, 0, 64, 64, 0, 0, 0, 0, 0, GL_CCW, GL_FRONT, 1, 0 },
    { 0, 0, 64, 64, 0, 0, 0, 0, 0, GL_CW, GL_BACK, 1, 0 },
    { 0, 0, 64, 64, 0, 0, 0, 0, 0, GL_CW, GL_FRONT, 1, 0 },
    { 0, 0, 64, 64, 0, 0, 0, 0, 0, GL_CW, GL_FRONT_AND_BACK, 1, 0 },
    { 0, 0, 64, 64, 0, 0, 0, 0, 0, GL_CCW, 0, 0, 0 },           /* no depth attached */
    { 0, 0, 64, 64, 0, 0, 0, 0, 0, GL_CCW, 0, 0, 1 },           /* ... with the test on */
    { 0, 0, 64, 64, 1, 5, 7, 50, 30, GL_CW, GL_BACK, 0, 1 },    /* all together */
    { 0, 0, 64, 64, 0, 0, 0, 0, 0, GL_CCW, 0, 1, 1 }            /* a Z buffer of zeros: nothing passes */
};
#define NSTATES (sizeof(states) / sizeof(states[0]))

static void Set(const struct State *s)
{
    Core_Viewport(&core, s->vx, s->vy, s->vw, s->vh);
    Core_Enable(&core, GL_SCISSOR_TEST, (ULONG) s->scissor);
    if (s->scissor)
        Core_Scissor(&core, s->sx, s->sy, s->sw, s->sh);
    Core_FrontFace(&core, s->front);
    Core_Enable(&core, GL_CULL_FACE, s->cull != 0);
    if (s->cull)
        Core_CullFace(&core, s->cull);
    Core_Enable(&core, GL_DEPTH_TEST, s->test);
}

/* the client's state is what the program set, whatever the draw did with it */
static ULONG Kept(const struct State *s)
{
    return core.vp_x == s->vx && core.vp_y == s->vy && core.vp_w == s->vw && core.vp_h == s->vh
        && (!s->scissor || (core.sc_x == s->sx && core.sc_y == s->sy && core.sc_w == s->sw && core.sc_h == s->sh))
        && core.front_face == s->front && ((core.enables & EN_DEPTH_TEST) != 0) == (s->test != 0)
        && ((core.enables & EN_SCISSOR) != 0) == (s->scissor != 0)
        && ((core.enables & EN_CULL_FACE) != 0) == (s->cull != 0);
}

static void test_state(void)
{
    ULONG i, kind, twice;
    const struct State *s;
    char name[64];

    for (i = 0; i < NSTATES; i++)
        for (twice = 0; twice < 2; twice++)
            for (kind = 0; kind < 4; kind++)
            {
                s = &states[i];
                Fresh();
                On(s->depth);
                Use(kind);
                Set(s);
                Draw();
                CHECK(Kept(s));
                if (twice)
                    Draw();                 /* nothing changed: nothing of the window's goes out */
                CHECK(Kept(s));
                snprintf(name, sizeof(name), "state-%lu-%s", (unsigned long) i, kind_name[kind]);
                Render(name);
                Keep(pic[kind]);
                KeepRegs(regs[kind]);
                CHECK_INT(Differ(pic[kind], pic[FF], F_ * F_), 0);
                CHECK_INT(RegsDiffer(regs[kind], regs[FF], name), 0);
                if (s->vw == 64 && !(s->test && s->depth))
                {
                    hidden = Hidden(s->front, s->cull);
                    if (!s->scissor)
                        CHECK_INT(Wrong(pic[kind], 0, 0, F_, F_), 0);
                    else if (s->sw > 0 && s->sh > 0 && s->sx < F_ && s->sy < F_ && s->sy + s->sh > 0)
                        CHECK_INT(Wrong(pic[kind], s->sx, s->sy, s->sx + s->sw, s->sy + s->sh), 0);
                    hidden = 0;
                }
                if (s->test && s->depth)
                    CHECK_INT(LitOf(pic[kind]), 0);     /* the Z buffer attached is the one tested */
            }
}

/* Client changes between the draws of one frame, each draw in its own
 * place: a change after the first draw goes out upright too */
static void Change(ULONG i)
{
    switch (i)
    {
        case 0:  break;
        case 1:  Core_Viewport(&core, 10, 2, 30, 20); break;
        case 2:  Core_Enable(&core, GL_SCISSOR_TEST, 1); Core_Scissor(&core, 0, 0, 40, 26); break;
        case 3:  Core_Viewport(&core, 0, 0, F_, F_); break;
        case 4:  Core_Scissor(&core, 30, 30, 34, 10); break;
        case 5:  Core_Enable(&core, GL_CULL_FACE, 1); break;
        case 6:  Core_FrontFace(&core, GL_CW); break;
        case 7:  Core_Enable(&core, GL_SCISSOR_TEST, 0); break;
        case 8:  Core_CullFace(&core, GL_FRONT); break;
        case 9:  Core_Enable(&core, GL_DEPTH_TEST, 1); break;
        case 10: Core_Enable(&core, GL_BLEND, 1); Core_BlendFunc(&core, GL_ONE, GL_ONE); break;
        case 11: Core_ShadeModel(&core, GL_FLAT); break;
        case 12: Core_Enable(&core, GL_CULL_FACE, 0); break;
        case 13: Core_ColorMask(&core, 1, 1, 0, 1); break;
        case 14: Core_Translatef(&core, 3.0f, 2.0f, 0.0f); break;
        case 15: Core_DepthRange(&core, 0.25, 0.75); break;
        case 16: core.dirty |= D_INIT; by_hand = 1; break;  /* the whole state in the middle */
        case 17: Core_Viewport(&core, 0, 8, F_, 50); break;
        default: Core_Forget(&core); by_hand = 1; break;
    }
}
#define NCHANGE 19

static void test_changes(void)
{
    ULONG upto, i, kind, depth;
    char name[64];

    for (depth = 0; depth < 2; depth++)
        for (upto = 1; upto <= NCHANGE; upto++)
            for (kind = 0; kind < 4; kind++)
            {
                Fresh();
                On(depth);
                Use(kind);
                Draw();
                for (i = 0; i < upto; i++)
                {
                    Change(i);
                    Draw();
                }
                snprintf(name, sizeof(name), "changes-%lu-%s", (unsigned long) upto, kind_name[kind]);
                Render(name);
                Keep(pic[kind]);
                KeepRegs(regs[kind]);
                CHECK_INT(Differ(pic[kind], pic[FF], F_ * F_), 0);
                CHECK_INT(RegsDiffer(regs[kind], regs[FF], name), 0);
            }
}

/* The window after the framebuffer: as if there had been none. Its first
 * draw as the first, or after a draw into the texture that changed nothing */
static ULONG win[2][W_ * H_];

static void WindowDraw(ULONG with, ULONG kind, const struct State *s)
{
    LONG x, y;

    Fresh();
    Use(kind);
    if (with)
    {
        On(s->depth);
        Set(s);
        Draw();
        Core31_FboOff(&core);
    }
    Set(s);
    Core_Viewport(&core, 20, 30, 200, 150);
    Draw();
    Render("window");
    for (y = 0; y < H_; y++)
        for (x = 0; x < W_; x++)
            win[with][y * W_ + x] = Sim_Pixel(&sim, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, (ULONG) x, (ULONG) y);
    KeepRegs(regs[with]);
}

static void test_window(void)
{
    ULONG i, kind, n;

    for (i = 0; i < NSTATES; i++)
        for (kind = 0; kind < 4; kind++)
        {
            WindowDraw(0, kind, &states[i]);
            WindowDraw(1, kind, &states[i]);
            CHECK_INT(Differ(win[1], win[0], W_ * H_), 0);
            if (regs[0][NREGS - 2] != 0)    /* (an empty scissor box: the fixed function sends nothing) */
                CHECK_INT(RegsDiffer(regs[1], regs[0], "window"), 0);
        }
    /* and it can fail: the picture is there, GL's y up */
    WindowDraw(1, BOTH, &states[0]);
    for (n = i = 0; i < W_ * H_; i++)
        n += win[1][i] != 0;
    CHECK(n > 5000);
    CHECK(win[1][(H_ - 1 - (30 + 14 * 150 / 64)) * W_ + 20 + 16 * 200 / 64] == 0xff0000UL);
}

/* A program enabled that is not valid: GL_INVALID_OPERATION once, no draw,
 * nothing sent, the client's state as it was; with a program again the draw
 * is upright, whatever was due before */
static void test_refused(void)
{
    ULONG kind;
    ULONG *at;
    struct State s;

    for (kind = 1; kind < 3; kind++)
    {
        s = states[25];                     /* everything set, no depth, the test on */
        Fresh();
        On(0);
        Set(&s);
        Use(kind);
        if (kind == FS)
            VProg_FsBind(&core, NULL);
        else
            VProg_Bind(&core, NULL);
        CHECK_INT(VProg_Enabled(&core), 1);
        CHECK_INT(VProg_Active(&core), 0);
        at = cs.ptr;
        CHECK_INT(Core31_Prep(&core), R2_OK);
        CHECK_INT(core.error, GL_NO_ERROR);         /* glDrawPixels: as before, none */
        CHECK_INT(Prep(), 1);
        CHECK(cs.ptr == at);
        CHECK(core.dirty & D_INIT);
        CHECK(Kept(&s));
        CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        Use(kind);
        s = states[0];
        Set(&s);
        Draw();
        CHECK(Kept(&s));
        Render("refused");
        Keep(pic[kind]);
        CHECK_INT(Wrong(pic[kind], 0, 0, F_, F_), 0);
    }
}

/* glBegin inside glBegin / glEnd comes through Core31_Prep too: nothing may
 * go out between the open packet's header and its vertices */
static void test_inbegin(void)
{
    ULONG kind, due;
    ULONG *at;

    for (due = 0; due < 2; due++)
        for (kind = 0; kind < 4; kind++)
        {
            Fresh();
            On(1);
            Use(kind);
            CHECK_INT(Prep(), 0);
            Core_Begin(&core, GL_QUADS);
            Core_Color4ub(&core, 255, 0, 0, 255);
            Core_Vertex3f(&core, 4.0f, 6.0f, 0.0f);
            Core_Vertex3f(&core, 28.0f, 6.0f, 0.0f);
            if (due)
                core.dirty |= D_INIT;
            at = cs.ptr;
            CHECK_INT(Prep(), 0);                           /* the nested glBegin's */
            CHECK(cs.ptr == at);
            Core_Begin(&core, GL_LINES);
            CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
            Core_Vertex3f(&core, 28.0f, 22.0f, 0.0f);
            Core_Vertex3f(&core, 4.0f, 22.0f, 0.0f);
            Core_Color4ub(&core, 0, 255, 0, 255);
            Quad(34, 28, 58, 50, 0.5f, 0);
            Core_Color4ub(&core, 0, 0, 255, 255);
            Quad(10, 54, 50, 60, -0.5f, 1);
            Core_End(&core);
            Post();
            Render("inbegin");
            Keep(pic[kind]);
            CHECK_INT(Wrong(pic[kind], 0, 0, F_, F_), 0);
        }
}

/* A context whose window has a Z24S8 buffer (glStencilFunc asked for one):
 * the framebuffer's own Z16, the window's registers back afterwards */
static void test_z24(void)
{
    ULONG kind, depth, draws, n, i;
    char name[64];

    for (n = 0; n < 24; n++)
    {
        kind = n & 3;
        depth = (n >> 2) & 1;
        draws = 1 + (n >> 3);           /* 1: the state due, 2: nothing, 3: a block */
        Fresh();
        Core31_StencilFunc(&core, GL_ALWAYS, 0, 0xff);
        CHECK_INT(Core31_Z24(&core), GL_NO_ERROR);
        Use(kind);
        Draw();                         /* the window's */
        On(depth);
        Core_Enable(&core, GL_DEPTH_TEST, 1);
        for (i = 0; i < draws; i++)
        {
            if (i == 2)
                Core_Enable(&core, GL_BLEND, 1);
            Draw();
        }
        snprintf(name, sizeof(name), "z24-%lu-%lu-%s", (unsigned long) depth, (unsigned long) draws,
                 kind_name[kind]);
        Render(name);
        Keep(pic[kind]);
        KeepRegs(regs[kind]);
        CHECK_INT(RegsDiffer(regs[kind], regs[FF], name), 0);
        CHECK_INT(Wrong(pic[kind], 0, 0, F_, F_) != 0, depth);  /* attached: zeros, nothing passes */
        CHECK_INT(LitOf(pic[kind]) == 0, depth);
        CHECK_HEX(sim.reg[R_RB3D_ZSTENCILCNTL / 4] & 0xfUL, R_DEPTH_FORMAT_16BIT_INT_Z);
        Core31_FboOff(&core);
        Core_Enable(&core, GL_BLEND, 0);
        for (i = 0; i < 2; i++)
            Draw();
        Render("z24-window");
        CHECK_HEX(sim.reg[R_RB3D_ZSTENCILCNTL / 4] & 0xfUL, R_DEPTH_FORMAT_24BIT_INT_Z);
        CHECK_HEX(sim.reg[R_RB3D_DEPTHOFFSET / 4], core.target.depth_gpu);
        CHECK(sim.reg[R_RB3D_CNTL / 4] & R_Z_ENABLE);
    }
}

/* 2048 rows: the viewport's Y sent another way (clrfinal.c Core_CoordFit) */
static void test_tall(void)
{
    ULONG kind, i;
    static const LONG vy[4] = { 0, 100, -40, 1990 };
    static const LONG vh[4] = { 2048, 1500, 2048, 58 };

    for (i = 0; i < 4; i++)
        for (kind = 0; kind < 4; kind++)
        {
            FreshSize(F_, 2048);
            CHECK_INT(Core31_FboOn(&core, FBTEX, 0, NONE, 0), GL_NO_ERROR);
            Use(kind);
            Core_Viewport(&core, 0, vy[i], F_, vh[i]);
            Core_Enable(&core, GL_SCISSOR_TEST, 1);
            Core_Scissor(&core, 2, 7, 60, 2030);
            Draw();
            Render("tall");
            KeepRegs(regs[kind]);
            CHECK_INT(RegsDiffer(regs[kind], regs[FF], "tall"), 0);
        }
}

/* The command buffer at its end somewhere in the draw. The owner empties it
 * as the library does (lib/card.c): the frame dropped with a rebase, whose
 * window moved, or run -- and with a second GL context the state forgotten.
 * What is in the buffer after the draw is the draw, whole and upright. */
static ULONG need_how, needs;

static LONG Need(struct R2Cs *s, ULONG ndw)
{
    if (ndw > (65536UL - 2048) / 2)
        return R2_ETOOBIG;                  /* lib/card.c's Need */
    needs++;
    s->ptr = stream;
    s->end = stream + sizeof(stream) / 4;
    s->immd = NULL;
    if (need_how == 0)
        Core_Rebase(&core, TEX_GPU, COLOR_GPU + 0x4000, DEPTH_GPU + 0x4000);
    else
        Core_Forget(&core);
    return R2_OK;
}

static void test_room(void)
{
    ULONG kind, how, left, second, hit;

    for (how = 0; how < 2; how++)
        for (second = 0; second < 2; second++)
            for (kind = 0; kind < 4; kind++)
            {
                hit = 0;
                for (left = 0; left < 14000; left += (left < 3000) ? 37 : 211)
                {
                    Fresh();
                    On(0);
                    Use(kind);
                    Core_Enable(&core, GL_DEPTH_TEST, 1);
                    if (second)
                    {
                        Draw();
                        Core_Scissor(&core, 0, 0, F_, F_);      /* a block due, not the state */
                    }
                    cs.need = Need;
                    cs.owner = NULL;
                    needs = 0;
                    need_how = how;
                    cs.end = cs.ptr + left;
                    Draw();
                    hit += needs;
                    CHECK(needs <= 1);
                    cs.need = NULL;
                    CHECK_HEX(core.target.color_gpu, fbtex_gpu);
                    if (needs == 0 && second)
                        continue;                       /* no flush: the other tests' case */
                    Render("room");
                    Keep(pic[kind]);
                    CHECK_INT(Wrong(pic[kind], 0, 0, F_, F_), 0);
                    if (Wrong(pic[kind], 0, 0, F_, F_) != 0)
                    {
                        printf("  room: %s, %s, %lu dwords left: %lu pixels wrong\n", kind_name[kind],
                               how ? "forgotten" : "dropped", (unsigned long) left,
                               (unsigned long) Wrong(pic[kind], 0, 0, F_, F_));
                        break;
                    }
                    /* the window's place is the rebase's, not the texture's */
                    Core31_FboOff(&core);
                    CHECK_HEX(core.target.color_gpu, (how == 0 && needs) ? COLOR_GPU + 0x4000 : COLOR_GPU);
                }
                CHECK(hit > 50);
            }
}

/* The buffer full in the bind itself (the flush of a program's last draw asks
 * for room there) or in the way back: the frame dropped by a rebase, or
 * forgotten. The target is the texture's, and behind it the window's at its
 * new place. Inside glBegin the bind sends nothing. */
static void test_bindroom(void)
{
    ULONG kind, how, left, hit, moved, stale;
    ULONG *at;

    for (how = 0; how < 2; how++)
        for (kind = 0; kind < 4; kind++)
        {
            hit = stale = 0;
            for (left = 0; left < 1200; left += 1 + (left > 12) * 60)
            {
                Fresh();
                Use(kind);
                On(0);
                Draw();
                cs.need = Need;
                cs.owner = NULL;
                needs = 0;
                need_how = how;
                cs.end = cs.ptr + left;
                Core31_FboOff(&core);
                cs.need = NULL;
                cs.end = stream + sizeof(stream) / 4;
                hit += needs;
                CHECK(needs <= 1);
                moved = (how == 0 && needs) ? 0x4000UL : 0UL;
                stale += core.target.color_gpu != COLOR_GPU + moved || core.target.depth_gpu != DEPTH_GPU + moved;
                CHECK(core.target.width == W_ && core.target.height == H_);
            }
            if (stale != 0)
                printf("  bindroom: %s, %s: back to the window's old place %lu times\n", kind_name[kind],
                       how ? "forgotten" : "dropped", (unsigned long) stale);
            CHECK_INT(stale, 0);
            CHECK(hit > 10);
            hit = 0;
            for (left = 0; left < 1200; left += 1 + (left > 12) * 60)
            {
                Fresh();
                Use(kind);
                Draw();
                cs.need = Need;
                cs.owner = NULL;
                needs = 0;
                need_how = how;
                cs.end = cs.ptr + left;
                On(0);
                cs.need = NULL;
                cs.end = stream + sizeof(stream) / 4;
                hit += needs;
                CHECK(needs <= 1);
                moved = (how == 0 && needs) ? 0x4000UL : 0UL;
                CHECK_HEX(core.target.color_gpu, fbtex_gpu);
                Draw();
                Render("bindroom");
                Keep(pic[kind]);
                CHECK_INT(Wrong(pic[kind], 0, 0, F_, F_), 0);
                Core31_FboOff(&core);
                CHECK_HEX(core.target.color_gpu, COLOR_GPU + moved);
                CHECK_HEX(core.target.depth_gpu, DEPTH_GPU + moved);
            }
            CHECK(hit > 10);
        }
    for (kind = 0; kind < 4; kind++)
    {
        Fresh();
        Use(kind);
        CHECK_INT(Prep(), 0);
        Core_Begin(&core, GL_TRIANGLES);
        Core_Vertex3f(&core, 4.0f, 6.0f, 0.0f);
        at = cs.ptr;
        On(0);
        CHECK(cs.ptr == at);
    }
}

/* ... and in a glClear: the framebuffer cleared, not the window (a clear is
 * in window coordinates: what it leaves is the box, whole) */
static void test_clearroom(void)
{
    ULONG kind, left, hit, bad;
    LONG x, y;

    for (kind = 0; kind < 4; kind++)
    {
        hit = 0;
        for (left = 0; left < 3000; left += 13)
        {
            Fresh();
            On(1);
            Use(kind);
            Core_Enable(&core, GL_SCISSOR_TEST, 1);
            Core_Scissor(&core, 40, 3, 20, 9);
            Core_ClearColor(&core, 1.0f, 1.0f, 1.0f, 1.0f);
            cs.need = Need;
            needs = 0;
            need_how = 0;
            cs.end = cs.ptr + left;
            Core_Clear(&core, GL_COLOR_BUFFER_BIT);
            cs.need = NULL;
            hit += needs;
            Render("clearroom");
            bad = 0;
            for (y = 0; y < F_; y++)
                for (x = 0; x < F_; x++)
                    bad += Tx(x, y) != ((x >= 40 && x < 60 && y >= 3 && y < 12) ? 0xffffffUL : 0UL);
            CHECK_INT(bad, 0);
        }
        CHECK(hit > 50);
    }
}

/* The stream of a program's first draw into the framebuffer: register for
 * register what the same draw sends into a window of that size, only the
 * values of the target's direction and addresses are others. And the draw's
 * own VProg_Prepare finds nothing left to do. */
static ULONG one[4000], n_one;

static void test_stream(void)
{
    struct CoreTarget t;
    ULONG kind, i, at, h, r, cnt, k, same, diff_at;
    ULONG *from;

    for (kind = 1; kind < 4; kind++)
    {
        Fresh();
        t = core.target;
        t.width = t.height = F_;
        t.color_pitch = F_;
        t.color_format = R_COLOR_FORMAT_ARGB8888;
        t.depth_pitch = F_;
        Core_Retarget(&core, &t);
        Use(kind);
        from = cs.ptr;
        Draw();
        n_one = (ULONG) (cs.ptr - from);
        CHECK(n_one < 4000);
        memcpy(one, from, n_one * 4);

        Fresh();
        On(0);
        Use(kind);
        from = cs.ptr;
        CHECK_INT(Core31_Prep(&core), R2_OK);
        i = (ULONG) (cs.ptr - from);
        CHECK(i > 100);
        CHECK_HEX(core.dirty, 0);
        CHECK_INT(VProg_Prepare(&core), 0);
        CHECK_INT((ULONG) (cs.ptr - from), i);          /* nothing */
        Vertices();
        Post();
        CHECK_INT((ULONG) (cs.ptr - from), n_one);

        /* walk both */
        same = 1;
        diff_at = 0;
        for (at = 0; at < n_one && same; )
        {
            h = R2Cs_Swap32(one[at]);
            if (from[at] != one[at])
                same = 0;
            cnt = ((h >> 30) == 2) ? 0 : ((h >> 16) & 0x3fffUL) + 1;
            for (k = 1; k <= cnt && at + k < n_one; k++)
            {
                if (from[at + k] == one[at + k])
                    continue;
                r = ((h >> 30) != 0) ? 0 : ((h & 0x7fffUL) << 2) + ((h & 0x8000UL) ? 0 : 4 * (k - 1));
                /* (the four that must be others; the TCL's culling must not) */
                diff_at |= (r == R_RB3D_COLOROFFSET) ? 1UL : (r == R_RB3D_DEPTHOFFSET) ? 2UL
                         : (r == R_SE_VPORT_XSCALE + 8) ? 4UL : (r == R_SE_CNTL) ? 8UL : 0UL;
                if (r != R_RB3D_COLOROFFSET && r != R_RB3D_DEPTHOFFSET && r != R_SE_VPORT_XSCALE + 8
                    && r != R_SE_VPORT_XSCALE + 12 && r != R_SE_CNTL)
                {
                    printf("  stream: %s, dword %lu (register 0x%04lx) differs\n", kind_name[kind],
                           (unsigned long) (at + k), (unsigned long) r);
                    same = 0;
                }
            }
            at += 1 + cnt;
        }
        CHECK(same);
        CHECK_HEX(diff_at, 15);
    }
}

/* glClear as the first call after the bind: its box is upright by itself */
static void test_clear(void)
{
    ULONG kind, how, bad;
    LONG x, y;

    for (how = 0; how < 3; how++)
        for (kind = 0; kind < 4; kind++)
        {
            Fresh();
            if (how == 1)
                Draw();
            On(1);
            Use(kind);
            if (how == 2)
                Present();                  /* (no caller does; D_INIT as after one) */
            Core_Enable(&core, GL_SCISSOR_TEST, 1);
            Core_Scissor(&core, 40, 3, 20, 9);
            Core_ClearColor(&core, 1.0f, 1.0f, 1.0f, 1.0f);
            VProg_Quiet(&core, 1);
            Core_Clear(&core, GL_COLOR_BUFFER_BIT);
            VProg_Quiet(&core, 0);
            Render("clear");
            bad = 0;
            for (y = 0; y < F_; y++)
                for (x = 0; x < F_; x++)
                    bad += Tx(x, y) != ((x >= 40 && x < 60 && y >= 3 && y < 12) ? 0xffffffUL : 0UL);
            CHECK_INT(bad, 0);
        }
}

/* GLU's quadrics (compat.c): each strip its own glBegin, which goes out as
 * the X31 hooks' does (Core31_BeginX) -- first after the bind, behind a
 * glClear (which leaves the window's viewport in the card), after a direct
 * draw; filled, as lines, as points. Up to 0.76 the first two came out
 * upside down. The library's hook prepares a program ahead of them
 * (lib/rglcompat.c), so does this. */
static void Quadric(ULONG which, const struct CoreQuadric *q)
{
    if (VProg_Enabled(&core))
        CHECK_INT(VProg_Prepare(&core), 0);
    Core_Color4ub(&core, 255, 255, 255, 255);
    if (which == 0)
        Core_Sphere(&core, q, 10.0f, 8, 4);
    else if (which == 1)
        Core_Cylinder(&core, q, 10.0f, 6.0f, 1.0f, 8, 2);
    else
        Core_Disk(&core, q, 3.0f, 10.0f, 8, 2);
}

static void test_quadrics(void)
{
    static const ULONG style[3] = { GLU_FILL_Q, GLU_LINE_Q, GLU_POINT_Q };
    struct CoreQuadric q;
    ULONG kind, after, which, i;
    LONG x, y;
    ULONG in, out;

    for (which = 0; which < 3; which++)
        for (i = 0; i < 3; i++)
            for (after = 0; after < 3; after++)
                for (kind = 0; kind < 4; kind++)
                {
                    q.normals = GLU_NONE_Q;
                    q.texture = 0;
                    q.style = style[i];
                    q.orientation = GLU_OUTSIDE_Q;
                    Fresh();
                    On(0);
                    Core_Enable(&core, GL_DEPTH_TEST, 1);   /* no depth attached: nothing to fail */
                    Use(kind);
                    Core_MatrixMode(&core, GL_PROJECTION);
                    Core_LoadIdentity(&core);
                    Core_Ortho(&core, 0.0, (double) F_, 0.0, (double) F_, -20.0, 20.0);
                    Core_MatrixMode(&core, GL_MODELVIEW);
                    Core_Translatef(&core, 20.0f, 14.0f, 0.0f);     /* low on the left */
                    if (after == 1)
                    {
                        VProg_Quiet(&core, 1);
                        Core_Clear(&core, GL_COLOR_BUFFER_BIT);
                        VProg_Quiet(&core, 0);
                    }
                    if (after == 2)
                    {
                        CHECK_INT(Prep(), 0);
                        Core_Begin(&core, GL_TRIANGLES);
                        Core_End(&core);
                        Post();
                    }
                    Quadric(which, &q);
                    Render("quadrics");
                    in = out = 0;
                    for (y = 0; y < F_; y++)
                        for (x = 0; x < F_; x++)
                        {
                            if (Tx(x, y) == 0)
                                continue;
                            if (x >= 9 && x <= 31 && y >= 3 && y <= 25)
                                in++;
                            else
                                out++;
                        }
                    CHECK(in >= 8);
                    CHECK_INT(out, 0);
                    KeepRegs(regs[kind]);
                    CHECK_INT(RegsDiffer(regs[kind], regs[FF], "quadrics"), 0);
                }
}

/* one test, and its failures by themselves */
static void Run(const char *name, void (*test)(void))
{
    int failed;

    failed = tk_fail;
    test();
    if (tk_fail != failed)
        printf("  %s: %d checks failed\n", name, tk_fail - failed);
}

int main(int argc, char **argv)
{
    (void) argv;
    verbose = argc > 1;
    vram = (ULONG *) malloc(VRAM_SIZE);
    if (vram == NULL)
        return 1;
    LoadProg();
    LoadShader();
    Run("first", test_first);
    Run("state", test_state);
    Run("changes", test_changes);
    Run("window", test_window);
    Run("refused", test_refused);
    Run("inbegin", test_inbegin);
    Run("z24", test_z24);
    Run("tall", test_tall);
    Run("room", test_room);
    Run("bindroom", test_bindroom);
    Run("clearroom", test_clearroom);
    Run("stream", test_stream);
    Run("clear", test_clear);
    Run("quadrics", test_quadrics);
    Unuse();
    VProg_Free(&core);
    Core31_Free(&core);
    Core_Free(&core);
    free(vram);
    return tk_done("test_fboprog");
}
