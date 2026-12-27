/*
 * glv31.c -- GLV31: minigl.library 31.0's slots 206-275 on RadeonGL
 * (docs/plan-v31-2026-12.md; 2026-12-12, milestone M0 on).
 *
 *   GLV31 [SWEEP] [VERBOSE]
 *
 * First the library: version 31 or later and a dispatch table of at least
 * the 275 slots this program was built against (sdk/minigl-31). An older
 * library gets no call into the new slots (its table is shorter: the call
 * would jump through whatever follows it) and the program ends with rc 5.
 *
 * SWEEP: every new slot called once, with arguments a working library must
 * accept, in an order that makes sense (generate, bind, fill, query,
 * delete). Each call's GL error is printed: 0x0000 = taken, 0x0502 =
 * GL_INVALID_OPERATION (RadeonGL's answer for a slot that has no code yet,
 * which its log lists under "slots called but not implemented"). The sweep
 * judges nothing but that every call comes back.
 *
 * Then the cases, one per milestone's features. A case whose first call
 * answers GL_INVALID_OPERATION is "not implemented" (no failure); a case
 * that runs judges by pixels read back, which needs the card: on the null
 * card glReadPixels sees nothing and only the GL errors count.
 *
 * With r200shaders.library also a fragment shader and a vertex program
 * drawing into a framebuffer object as a frame's first draw (2026-12-27:
 * upside down up to 0.76); without it those are left out. Display lists,
 * gluDisk and a list of point sprites into it as a frame's first draw, too;
 * both front faces with GL_BACK and GL_FRONT culled, and two-sided lighting,
 * in the window and in it. Last, also with r200shaders.library alone: a
 * program's draws with a glBindFramebufferEXT right behind each.
 *
 * rc 0 PASS, 5 not offered (a library older than 31), 10 FAIL, 20 no setup.
 */
#include <exec/types.h>
#include <string.h>
#include <stdio.h>
#include <exec/libraries.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/minigl.h>
#include <proto/r200shaders.h>
#include <r200shaders.h>
#include "vp_transform.h"           /* build/glsmoke: tools/vpcompile.py --c-array */
#include "vp_long.h"

static const char ver[] = "$VER: GLV31 0.12 (27.12.2026)";

#ifndef GL_TEXTURE_CUBE_MAP
#define GL_TEXTURE_CUBE_MAP             0x8513
#define GL_TEXTURE_CUBE_MAP_POSITIVE_X  0x8515
#endif

#define W 640
#define H 480

static int fails;
static int verbose;
static int taken, notimpl, other;

/* --- the sweep -------------------------------------------------------------- */

static void Slot(int n, const char *name)
{
    GLenum e;

    e = glGetError();
    if (e == GL_NO_ERROR)
        taken++;
    else if (e == GL_INVALID_OPERATION)
        notimpl++;
    else
        other++;
    if (verbose || e != GL_INVALID_OPERATION)
        Printf("  %3ld %-40s 0x%04lx\n", (LONG) n, (LONG) name, (LONG) e);
}

static void Sweep(GLuint tex)
{
    static GLfloat verts[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
    static GLushort idx[3] = { 0, 1, 2 };
    static GLubyte img[4 * 4 * 4];
    static GLubyte img3[4 * 4 * 4 * 4];
    static GLubyte pal[256 * 4];
    static GLubyte palout[256 * 4];
    static GLubyte bits[8];
    static GLubyte dxt1[8];
    static GLubyte stip[128];
    static GLubyte stipout[128];
    static GLfloat w4[4] = { 1, 0, 0, 0 };
    static GLbyte wb[4];
    static GLshort ws[4];
    static GLint wi[4];
    static GLdouble wd[4] = { 1, 0, 0, 0 };
    static GLubyte wub[4];
    static GLushort wus[4];
    static GLuint wui[4];
    static GLfloat border[4] = { 1, 0, 0, 1 };
    static GLdouble eq[4] = { 1, 0, 0, 0 };
    GLdouble eqout[4];
    GLfloat f4[4];
    GLint i, iv[4];
    GLuint buf, rb, fb, tex2;
    GLvoid *p;
    int k;

    PutStr("GLV31 sweep: slot, call, GL error (0x0502 = no code yet)\n");
    for (k = 0; k < 256 * 4; k++)
        pal[k] = (GLubyte) k;

    /* 206-215 */
    glGetError();
    buf = 0;
    glGenBuffers(1, &buf);                                           Slot(206, "glGenBuffers");
    glBindBuffer(GL_ARRAY_BUFFER, buf);                              Slot(209, "glBindBuffer");
    glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STATIC_DRAW); Slot(210, "glBufferData");
    glBufferSubData(GL_ARRAY_BUFFER, 0, 12, verts);                  Slot(211, "glBufferSubData");
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &i);     Slot(212, "glGetBufferParameteriv");
    p = glMapBuffer(GL_ARRAY_BUFFER, GL_WRITE_ONLY);                 Slot(213, "glMapBuffer");
    if (p != NULL)
    {
        glUnmapBuffer(GL_ARRAY_BUFFER);                              Slot(214, "glUnmapBuffer");
    }
    else
    {
        glUnmapBuffer(GL_ARRAY_BUFFER);                              Slot(214, "glUnmapBuffer (nothing mapped)");
    }
    (void) glIsBuffer(buf);                                          Slot(208, "glIsBuffer");
    glBindBuffer(GL_ARRAY_BUFFER, 0);                                glGetError();
    glDeleteBuffers(1, &buf);                                        Slot(207, "glDeleteBuffers");
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLfloat) GL_LINEAR); Slot(215, "glTexParameterf");

    /* 216-232 */
    rb = fb = 0;
    glGenRenderbuffersEXT(1, &rb);                                   Slot(219, "glGenRenderbuffersEXT");
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, rb);                  Slot(217, "glBindRenderbufferEXT");
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH_COMPONENT16, 64, 64); Slot(220, "glRenderbufferStorageEXT");
    glGetRenderbufferParameterivEXT(GL_RENDERBUFFER_EXT, GL_RENDERBUFFER_WIDTH_EXT, &i); Slot(221, "glGetRenderbufferParameterivEXT");
    (void) glIsRenderbufferEXT(rb);                                  Slot(216, "glIsRenderbufferEXT");
    glGenFramebuffersEXT(1, &fb);                                    Slot(225, "glGenFramebuffersEXT");
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);                    Slot(223, "glBindFramebufferEXT");
    glGenTextures(1, &tex2);
    glBindTexture(GL_TEXTURE_2D, tex2);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGetError();
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, tex2, 0); Slot(228, "glFramebufferTexture2DEXT");
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, rb); Slot(230, "glFramebufferRenderbufferEXT");
    (void) glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT);          Slot(226, "glCheckFramebufferStatusEXT");
    glGetFramebufferAttachmentParameterivEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE_EXT, &i);              Slot(231, "glGetFramebufferAttachmentParameterivEXT");
    (void) glIsFramebufferEXT(fb);                                   Slot(222, "glIsFramebufferEXT");
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);                     glGetError();
    /* 1D and 3D attachments with no framebuffer bound: GL_INVALID_OPERATION by the spec */
    glFramebufferTexture1DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, 0, 0); Slot(227, "glFramebufferTexture1DEXT (fb 0: 0x0502 is right)");
    glFramebufferTexture3DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_3D, 0, 0, 0); Slot(229, "glFramebufferTexture3DEXT (fb 0: 0x0502 is right)");
    glGenerateMipmapEXT(GL_TEXTURE_2D);                              Slot(232, "glGenerateMipmapEXT");
    glDeleteFramebuffersEXT(1, &fb);                                 Slot(224, "glDeleteFramebuffersEXT");
    glDeleteRenderbuffersEXT(1, &rb);                                Slot(218, "glDeleteRenderbuffersEXT");
    glDeleteTextures(1, &tex2);
    glBindTexture(GL_TEXTURE_2D, tex);
    glGetError();

    /* 233-236 */
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, border); Slot(233, "glTexParameterfv");
    iv[0] = GL_REPEAT;
    glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, iv);          Slot(234, "glTexParameteriv");
    glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, f4); Slot(235, "glGetTexParameterfv");
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, iv);       Slot(236, "glGetTexParameteriv");

    /* 237-251 */
    glWeightbvARB(1, wb);                                            Slot(237, "glWeightbvARB");
    glWeightsvARB(1, ws);                                            Slot(238, "glWeightsvARB");
    glWeightivARB(1, wi);                                            Slot(239, "glWeightivARB");
    glWeightfvARB(1, w4);                                            Slot(240, "glWeightfvARB");
    glWeightdvARB(1, wd);                                            Slot(241, "glWeightdvARB");
    glWeightubvARB(1, wub);                                          Slot(242, "glWeightubvARB");
    glWeightusvARB(1, wus);                                          Slot(243, "glWeightusvARB");
    glWeightuivARB(1, wui);                                          Slot(244, "glWeightuivARB");
    glWeightPointerARB(1, GL_FLOAT, 0, w4);                          Slot(245, "glWeightPointerARB");
    glVertexBlendARB(1);                                             Slot(246, "glVertexBlendARB");
    glCurrentPaletteMatrixARB(0);                                    Slot(247, "glCurrentPaletteMatrixARB");
    glMatrixIndexubvARB(1, wub);                                     Slot(248, "glMatrixIndexubvARB");
    glMatrixIndexusvARB(1, wus);                                     Slot(249, "glMatrixIndexusvARB");
    glMatrixIndexuivARB(1, wui);                                     Slot(250, "glMatrixIndexuivARB");
    glMatrixIndexPointerARB(1, GL_UNSIGNED_BYTE, 0, wub);            Slot(251, "glMatrixIndexPointerARB");

    /* 252-262 */
    glStencilFunc(GL_ALWAYS, 0, 0xff);                               Slot(252, "glStencilFunc");
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);                          Slot(253, "glStencilOp");
    glStencilMask(0xff);                                             Slot(254, "glStencilMask");
    glClearStencil(0);                                               Slot(255, "glClearStencil");
    glClearAccum(0.0f, 0.0f, 0.0f, 0.0f);                            Slot(257, "glClearAccum");
    glAccum(GL_MULT, 1.0f);                                          Slot(256, "glAccum");
    glVertexPointer(3, GL_FLOAT, 0, verts);
    glEnableClientState(GL_VERTEX_ARRAY);
    glGetError();
    glDrawRangeElements(GL_TRIANGLES, 0, 2, 3, GL_UNSIGNED_SHORT, idx); Slot(258, "glDrawRangeElements");
    glDisableClientState(GL_VERTEX_ARRAY);
    glColorTableEXT(GL_TEXTURE_2D, GL_RGBA, 256, GL_RGBA, GL_UNSIGNED_BYTE, pal);
    glGetError();
    glColorSubTableEXT(GL_TEXTURE_2D, 0, 4, GL_RGBA, GL_UNSIGNED_BYTE, pal); Slot(259, "glColorSubTableEXT");
    glGetColorTableEXT(GL_TEXTURE_2D, GL_RGBA, GL_UNSIGNED_BYTE, palout); Slot(260, "glGetColorTableEXT");
    glGetColorTableParameterivEXT(GL_TEXTURE_2D, GL_COLOR_TABLE_WIDTH, &i); Slot(261, "glGetColorTableParameterivEXT");
    glGetColorTableParameterfvEXT(GL_TEXTURE_2D, GL_COLOR_TABLE_WIDTH, f4); Slot(262, "glGetColorTableParameterfvEXT");

    /* 263-270 */
    glRasterPos4f(0.0f, 0.0f, 0.0f, 1.0f);                          Slot(263, "glRasterPos4f");
    glDrawPixels(4, 4, GL_RGBA, GL_UNSIGNED_BYTE, img);              Slot(264, "glDrawPixels");
    glBitmap(8, 8, 0.0f, 0.0f, 8.0f, 0.0f, bits);                    Slot(265, "glBitmap");
    glPixelZoom(1.0f, 1.0f);                                         Slot(266, "glPixelZoom");
    glGenTextures(1, &tex2);
    glBindTexture(GL_TEXTURE_2D, tex2);
    glGetError();
    glCompressedTexImage2DARB(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 4, 4, 0, 8, dxt1); Slot(267, "glCompressedTexImage2DARB");
    glCompressedTexSubImage2DARB(GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, dxt1); Slot(268, "glCompressedTexSubImage2DARB");
    glDeleteTextures(1, &tex2);
    glGenTextures(1, &tex2);
    glBindTexture(GL_TEXTURE_3D, tex2);
    glGetError();
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA, 4, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, img3); Slot(269, "glTexImage3D");
    glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 0, 4, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, img3); Slot(270, "glTexSubImage3D");
    glBindTexture(GL_TEXTURE_3D, 0);
    glDeleteTextures(1, &tex2);
    glBindTexture(GL_TEXTURE_2D, tex);
    glGetError();

    /* 271-275 */
    glClipPlane(GL_CLIP_PLANE0, eq);                                 Slot(271, "glClipPlane");
    glGetClipPlane(GL_CLIP_PLANE0, eqout);                           Slot(272, "glGetClipPlane");
    glLogicOp(GL_COPY);                                              Slot(273, "glLogicOp");
    for (k = 0; k < 128; k++)
        stip[k] = (GLubyte) ((k & 4) ? 0xaa : 0x55);
    glPolygonStipple(stip);                                          Slot(274, "glPolygonStipple");
    glGetPolygonStipple(stipout);                                    Slot(275, "glGetPolygonStipple");

    Printf("GLV31 sweep: %ld taken, %ld with no code yet (0x0502), %ld other errors\n",
           (LONG) taken, (LONG) notimpl, (LONG) other);
}


/* --- the cases ---------------------------------------------------------------- */

static int HasExt(const char *name)
{
    const char *e;
    const char *p;
    int n;

    e = (const char *) glGetString(GL_EXTENSIONS);
    if (e == NULL)
        return 0;
    for (n = 0; name[n] != 0; n++)
        ;
    for (p = e; *p != 0; p++)
    {
        int i;

        for (i = 0; i < n && p[i] == name[i]; i++)
            ;
        if (i == n && (p[n] == ' ' || p[n] == 0) && (p == e || p[-1] == ' '))
            return 1;
    }
    return 0;
}

static void Check(const char *what, int ok)
{
    Printf("  %-56s %s\n", (LONG) what, (LONG) (ok ? "PASS" : "FAIL"));
    if (!ok)
        fails++;
}

static void ErrCheck(const char *what, GLenum want)
{
    GLenum e;

    e = glGetError();
    if (e != want)
    {
        Printf("  %-56s FAIL (GL error 0x%04lx, want 0x%04lx)\n", (LONG) what, (LONG) e, (LONG) want);
        fails++;
    }
}

/* the pixel at the screen's (x, y), from the bottom */
static void Px(int x, int y, GLubyte *px)
{
    px[0] = px[1] = px[2] = px[3] = 0;
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
}

static int Same(const GLubyte *a, const GLubyte *b)
{
    int i;

    for (i = 0; i < 3; i++)
        if (a[i] > b[i] + 2 || b[i] > a[i] + 2)
            return 0;
    return 1;
}

/* a quad over the middle of the screen, two triangles by index, a colour per
 * corner: x y z r g b a (floats) */
struct QV { GLfloat x, y, z; GLubyte r, g, b, a; };
static const struct QV quad[4] = {
    { -0.5f, -0.5f, 0.0f, 255,   0,   0, 255 },
    {  0.5f, -0.5f, 0.0f,   0, 255,   0, 255 },
    {  0.5f,  0.5f, 0.0f,   0,   0, 255, 255 },
    { -0.5f,  0.5f, 0.0f, 255, 255, 255, 255 },
};
static const GLushort quadidx[6] = { 0, 1, 2, 0, 2, 3 };
static const int probe[3][2] = { { W / 2, H / 2 }, { W / 2 - 100, H / 2 - 80 }, { W / 2 + 100, H / 2 + 80 } };

static void QuadFrame(const GLvoid *idx, GLubyte got[3][4])
{
    int i;

    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    glFinish();
    for (i = 0; i < 3; i++)
        Px(probe[i][0], probe[i][1], got[i]);
    mglSwitchDisplay();
}

/* M2: vertex buffer objects against the same draw from the program's memory */
static void CaseVBO(void)
{
    GLubyte ref[3][4], got[3][4];
    struct QV green[4];
    struct QV *m;
    GLuint b[2];
    GLint iv;
    int i, seen;

    PutStr("GLV31 M2: vertex buffer objects\n");
    if (!HasExt("GL_ARB_vertex_buffer_object"))
    {
        PutStr("  not offered (no GL_ARB_vertex_buffer_object)\n");
        return;
    }
    glDisable(GL_TEXTURE_2D);
    glShadeModel(GL_SMOOTH);
    glGetError();
    /* the reference: the program's memory */
    glVertexPointer(3, GL_FLOAT, sizeof(struct QV), &quad[0].x);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(struct QV), &quad[0].r);
    QuadFrame(quadidx, ref);
    seen = 0;
    for (i = 0; i < 3; i++)
        seen |= ref[i][0] | ref[i][1] | ref[i][2];
    if (!seen)
        PutStr("  (no pixels read back: the null card -- GL errors only)\n");

    /* the same from two buffers: vertices and indices */
    glGenBuffers(2, b);
    glBindBuffer(GL_ARRAY_BUFFER, b[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glVertexPointer(3, GL_FLOAT, sizeof(struct QV), (const GLvoid *) 0);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(struct QV), (const GLvoid *) 12);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(quadidx), quadidx, GL_STATIC_DRAW);
    ErrCheck("buffers made", GL_NO_ERROR);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &iv);
    Check("GL_ELEMENT_ARRAY_BUFFER_BINDING", iv == (GLint) b[1]);
    glGetIntegerv(GL_VERTEX_ARRAY_BUFFER_BINDING, &iv);
    Check("GL_VERTEX_ARRAY_BUFFER_BINDING", iv == (GLint) b[0]);
    QuadFrame((const GLvoid *) 0, got);
    ErrCheck("a draw from two buffers", GL_NO_ERROR);
    if (seen)
        Check("static buffers: the same pixels as client arrays",
              Same(got[0], ref[0]) && Same(got[1], ref[1]) && Same(got[2], ref[2]));

    /* glBufferSubData: every corner green */
    for (i = 0; i < 4; i++)
    {
        green[i] = quad[i];
        green[i].r = 0; green[i].g = 255; green[i].b = 0;
    }
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(green), green);
    QuadFrame((const GLvoid *) 0, got);
    ErrCheck("glBufferSubData and a draw", GL_NO_ERROR);
    if (seen)
        Check("glBufferSubData: green", got[0][1] > 200 && got[0][0] < 40 && got[0][2] < 40);

    /* glMapBuffer: every corner red, through the mapped storage */
    m = (struct QV *) glMapBuffer(GL_ARRAY_BUFFER, GL_WRITE_ONLY);
    Check("glMapBuffer gives storage", m != NULL);
    if (m != NULL)
    {
        for (i = 0; i < 4; i++)
        {
            m[i].r = 255; m[i].g = 0; m[i].b = 0;
        }
        glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_MAPPED, &iv);
        Check("GL_BUFFER_MAPPED while mapped", iv == GL_TRUE);
        Check("glUnmapBuffer", glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE);
        QuadFrame((const GLvoid *) 0, got);
        if (seen)
            Check("glMapBuffer: red", got[0][0] > 200 && got[0][1] < 40 && got[0][2] < 40);
    }
    ErrCheck("map, unmap and a draw", GL_NO_ERROR);

    /* glBufferData with another size moves the storage: the arrays follow */
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad) + 64, NULL, GL_DYNAMIC_DRAW);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(quad), quad);
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &iv);
    Check("GL_BUFFER_SIZE after a new size", iv == (GLint) sizeof(quad) + 64);
    QuadFrame((const GLvoid *) 0, got);
    ErrCheck("a draw after the storage moved", GL_NO_ERROR);
    if (seen)
        Check("new storage: the same pixels as client arrays",
              Same(got[0], ref[0]) && Same(got[1], ref[1]) && Same(got[2], ref[2]));

    /* the errors */
    glBufferSubData(GL_ARRAY_BUFFER, 0, 4096, quad);
    ErrCheck("glBufferSubData past the end: GL_INVALID_VALUE", GL_INVALID_VALUE);
    Check("glUnmapBuffer when not mapped: FALSE", glUnmapBuffer(GL_ARRAY_BUFFER) == GL_FALSE);
    ErrCheck("... and GL_INVALID_OPERATION", GL_INVALID_OPERATION);
    glBindBuffer(0x1234, b[0]);
    ErrCheck("glBindBuffer to a wrong target: GL_INVALID_ENUM", GL_INVALID_ENUM);

    /* delete: the bindings back to 0 */
    glDeleteBuffers(2, b);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &iv);
    Check("GL_ARRAY_BUFFER_BINDING 0 after the delete", iv == 0);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &iv);
    Check("GL_ELEMENT_ARRAY_BUFFER_BINDING 0 after the delete", iv == 0);
    Check("glIsBuffer after the delete: FALSE", glIsBuffer(b[0]) == GL_FALSE);
    ErrCheck("the delete", GL_NO_ERROR);
    /* client arrays again, as before: the same pixels */
    glVertexPointer(3, GL_FLOAT, sizeof(struct QV), &quad[0].x);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(struct QV), &quad[0].r);
    QuadFrame(quadidx, got);
    if (seen)
        Check("client arrays again after the buffers", Same(got[0], ref[0]));
    ErrCheck("the end of the case", GL_NO_ERROR);
}


/* M3: the logic op, the polygon stipple, user clip planes -- the state and
 * its queries (the pictures: GLBench fill.logicop.xor, fill.stipple.exact,
 * geom.clipplanes.six) */
static void CaseM3(void)
{
    static const GLdouble eq[4] = { 1.0, -2.0, 0.5, 3.0 };
    GLdouble got[4];
    GLubyte pat[128], back[128];
    GLint iv;
    int i, ok;

    PutStr("GLV31 M3: logic op, stipple, clip planes\n");
    glGetIntegerv(GL_MAX_CLIP_PLANES, &iv);
    if (glGetError() != GL_NO_ERROR || iv < 6)
    {
        Printf("  not offered (GL_MAX_CLIP_PLANES %ld)\n", (LONG) iv);
        return;
    }
    Check("GL_MAX_CLIP_PLANES 6", iv == 6);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClipPlane(GL_CLIP_PLANE3, eq);
    glGetClipPlane(GL_CLIP_PLANE3, got);
    Check("glClipPlane / glGetClipPlane (identity modelview)",
          got[0] == 1.0 && got[1] == -2.0 && got[2] == 0.5 && got[3] == 3.0);
    glEnable(GL_CLIP_PLANE3);
    Check("glIsEnabled(GL_CLIP_PLANE3)", glIsEnabled(GL_CLIP_PLANE3) == GL_TRUE);
    Check("glIsEnabled(GL_CLIP_PLANE2) off", glIsEnabled(GL_CLIP_PLANE2) == GL_FALSE);
    glDisable(GL_CLIP_PLANE3);
    glClipPlane(GL_CLIP_PLANE5 + 1, eq);
    ErrCheck("glClipPlane(GL_CLIP_PLANE5 + 1): GL_INVALID_ENUM", GL_INVALID_ENUM);
    glLogicOp(GL_XOR);
    glGetIntegerv(GL_LOGIC_OP_MODE, &iv);
    Check("GL_LOGIC_OP_MODE GL_XOR", iv == GL_XOR);
    glEnable(GL_COLOR_LOGIC_OP);
    Check("glIsEnabled(GL_COLOR_LOGIC_OP)", glIsEnabled(GL_COLOR_LOGIC_OP) == GL_TRUE);
    glDisable(GL_COLOR_LOGIC_OP);
    glLogicOp(GL_COPY);
    glLogicOp(0x1600);
    ErrCheck("glLogicOp(a wrong op): GL_INVALID_ENUM", GL_INVALID_ENUM);
    for (i = 0; i < 128; i++)
        pat[i] = (GLubyte) (i * 37 + 5);
    glPolygonStipple(pat);
    glGetPolygonStipple(back);
    ok = 1;
    for (i = 0; i < 128; i++)
        if (pat[i] != back[i])
            ok = 0;
    Check("glPolygonStipple / glGetPolygonStipple", ok);
    glEnable(GL_POLYGON_STIPPLE);
    Check("glIsEnabled(GL_POLYGON_STIPPLE)", glIsEnabled(GL_POLYGON_STIPPLE) == GL_TRUE);
    glDisable(GL_POLYGON_STIPPLE);
    ErrCheck("the end of the case", GL_NO_ERROR);
}


/* M4: stencil -- 8 bits from the first stencil call (24 of depth then),
 * a mask written without colour and drawn through, GL_INCR clamping at 255
 * and GL_INCR_WRAP wrapping to 0, glClear of the stencil inside a scissor box */
static void Rect4(float x, float y, float w, float h)
{
    glBegin(GL_QUADS);
    glVertex2f(x, y);
    glVertex2f(x + w, y);
    glVertex2f(x + w, y + h);
    glVertex2f(x, y + h);
    glEnd();
}

static int Is(const GLubyte *px, int r, int g, int b)
{
    return (r ? px[0] > 200 : px[0] < 40) && (g ? px[1] > 200 : px[1] < 40) && (b ? px[2] > 200 : px[2] < 40);
}

static void CaseM4(void)
{
    GLubyte px[4];
    GLint bits, n;
    int seen;

    PutStr("GLV31 M4: stencil\n");
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (GLdouble) W, 0.0, (GLdouble) H, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_DEPTH_TEST);
    glGetError();
    bits = 0;
    glGetIntegerv(GL_STENCIL_BITS, &bits);
    Check("GL_STENCIL_BITS at least 8", bits >= 8);
    glClearStencil(0);
    ErrCheck("glClearStencil (the Z24S8 buffer made)", GL_NO_ERROR);
    n = 0;
    glGetIntegerv(GL_DEPTH_BITS, &n);
    Check("GL_DEPTH_BITS 24 with it", n == 24);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_STENCIL_TEST);
    /* 1 into a square, no colour */
    glStencilFunc(GL_ALWAYS, 1, 0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    Rect4(100.0f, 100.0f, 32.0f, 32.0f);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    /* green where it is 1, over more */
    glStencilFunc(GL_EQUAL, 1, 0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glColor3f(0.0f, 1.0f, 0.0f);
    Rect4(50.0f, 50.0f, 150.0f, 150.0f);
    ErrCheck("the stencil mask", GL_NO_ERROR);
    /* 254 inside a scissor box, then INCR twice: 255 (clamped); INCR_WRAP twice: 0 */
    glEnable(GL_SCISSOR_TEST);
    glScissor(300, 100, 64, 32);
    glClearStencil(254);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glStencilFunc(GL_ALWAYS, 0, 0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
    Rect4(300.0f, 100.0f, 32.0f, 32.0f);
    Rect4(300.0f, 100.0f, 32.0f, 32.0f);
    glStencilOp(GL_KEEP, GL_KEEP, GL_INCR_WRAP);
    Rect4(332.0f, 100.0f, 32.0f, 32.0f);
    Rect4(332.0f, 100.0f, 32.0f, 32.0f);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glStencilFunc(GL_EQUAL, 255, 0xff);
    glColor3f(1.0f, 0.0f, 0.0f);
    Rect4(290.0f, 90.0f, 90.0f, 60.0f);                 /* red where 255 */
    glStencilFunc(GL_EQUAL, 0, 0xff);
    glColor3f(0.0f, 0.0f, 1.0f);
    Rect4(290.0f, 90.0f, 90.0f, 60.0f);                 /* blue where 0: around, and the wrapped half */
    ErrCheck("GL_INCR, GL_INCR_WRAP, the scissored clear", GL_NO_ERROR);
    glDisable(GL_STENCIL_TEST);
    glFinish();
    Px(116, 116, px);
    seen = px[0] | px[1] | px[2];
    if (!seen)
        PutStr("  (no pixels read back: the null card -- GL errors only)\n");
    else
    {
        Check("drawn through the mask: green inside", Is(px, 0, 1, 0));
        Px(60, 60, px);
        Check("kept out by the mask: black outside", Is(px, 0, 0, 0));
        Px(316, 116, px);
        Check("GL_INCR from 254 twice: 255 (red)", Is(px, 1, 0, 0));
        Px(348, 116, px);
        Check("GL_INCR_WRAP from 254 twice: 0 (blue)", Is(px, 0, 0, 1));
        Px(295, 95, px);
        Check("outside the scissored clear: 0 (blue)", Is(px, 0, 0, 1));
    }
    mglSwitchDisplay();
}

#ifndef GL_TEXTURE_BASE_LEVEL
#define GL_TEXTURE_BASE_LEVEL 0x813C        /* GL 1.2 (not in 29.1's gl.h) */
#endif

/* M8: a framebuffer object -- a 64 x 64 RGBA8 texture with a Z16
 * renderbuffer: cleared blue, a red quad in its lower left, green near and
 * red far over the upper right (GL_LESS keeps green), white cleared inside
 * a scissor box at the lower right; then the texture drawn on the screen,
 * upright: GL's y 0 is the texture's t 0. And what is not supported says so. */
static void Quad2(float x0, float y0, float x1, float y1, float z)
{
    glBegin(GL_QUADS);
    glVertex3f(x0, y0, z);
    glVertex3f(x1, y0, z);
    glVertex3f(x1, y1, z);
    glVertex3f(x0, y1, z);
    glEnd();
}

static void CaseM8(void)
{
    GLuint tex, fb, rb, dt;
    GLubyte px[4];
    GLenum st;
    int seen;
    const char *ext;

    PutStr("GLV31 M8: framebuffer objects\n");
    ext = (const char *) glGetString(GL_EXTENSIONS);
    Check("GL_EXT_framebuffer_object listed", ext != NULL && strstr(ext, "GL_EXT_framebuffer_object") != NULL);
    glGetError();
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffersEXT(1, &fb);
    glGenRenderbuffersEXT(1, &rb);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
    st = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT);
    Check("nothing attached: INCOMPLETE_MISSING_ATTACHMENT", st == GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT_EXT);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, rb);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH_COMPONENT16, 64, 64);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, tex, 0);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, rb);
    st = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT);
    Check("RGBA8 + DEPTH_COMPONENT16: COMPLETE", st == GL_FRAMEBUFFER_COMPLETE_EXT);
    ErrCheck("building it", GL_NO_ERROR);
    glViewport(0, 0, 64, 64);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, 64.0, 0.0, 64.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glColor3f(1.0f, 0.0f, 0.0f);
    Quad2(0.0f, 0.0f, 32.0f, 32.0f, 0.0f);
    glColor3f(0.0f, 1.0f, 0.0f);
    Quad2(32.0f, 32.0f, 64.0f, 64.0f, 0.5f);       /* near */
    glColor3f(1.0f, 0.0f, 0.0f);
    Quad2(32.0f, 32.0f, 64.0f, 64.0f, -0.5f);      /* far: fails GL_LESS */
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_SCISSOR_TEST);
    glScissor(48, 0, 16, 16);
    glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    ErrCheck("drawing into it", GL_NO_ERROR);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    /* on the screen */
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (GLdouble) W, 0.0, (GLdouble) H, -1.0, 1.0);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindTexture(GL_TEXTURE_2D, tex);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, 0.0f); glVertex2f(400.0f, 300.0f);
    glTexCoord2f(1.0f, 0.0f); glVertex2f(464.0f, 300.0f);
    glTexCoord2f(1.0f, 1.0f); glVertex2f(464.0f, 364.0f);
    glTexCoord2f(0.0f, 1.0f); glVertex2f(400.0f, 364.0f);
    glEnd();
    glDisable(GL_TEXTURE_2D);
    glFinish();
    Px(10, 10, px);
    Px(408, 308, px);
    seen = px[0] | px[1] | px[2];
    if (!seen)
        PutStr("  (no pixels read back: the null card -- GL errors only)\n");
    else
    {
        Check("t 0 is GL's y 0: red at the lower left", Is(px, 1, 0, 0));
        Px(410, 352, px);
        Check("the clear's blue at the upper left", Is(px, 0, 0, 1));
        Px(452, 352, px);
        Check("Z16 in the FBO: the near green kept", Is(px, 0, 1, 0));
        Px(460, 304, px);
        Check("the scissored clear's white at the lower right", Is(px, 1, 1, 1));
        Px(444, 304, px);
        Check("outside the box: blue", Is(px, 0, 0, 1));
    }
    mglSwitchDisplay();
    /* glGenerateMipmapEXT: 2 x 2 checkers of black and white, level 2 grey */
    {
        static GLubyte ck[64 * 64 * 4];
        int i;

        for (i = 0; i < 64 * 64; i++)
        {
            GLubyte g = (GLubyte) ((((i % 64) / 2 + (i / 64) / 2) & 1) ? 255 : 0);

            ck[4 * i] = ck[4 * i + 1] = ck[4 * i + 2] = g;
            ck[4 * i + 3] = 255;
        }
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, ck);
        glGenerateMipmapEXT(GL_TEXTURE_2D);
        ErrCheck("glGenerateMipmapEXT", GL_NO_ERROR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 2);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_TEXTURE_2D);
        glBegin(GL_QUADS);
        glTexCoord2f(0.0f, 0.0f); glVertex2f(400.0f, 300.0f);
        glTexCoord2f(1.0f, 0.0f); glVertex2f(416.0f, 300.0f);
        glTexCoord2f(1.0f, 1.0f); glVertex2f(416.0f, 316.0f);
        glTexCoord2f(0.0f, 1.0f); glVertex2f(400.0f, 316.0f);
        glEnd();
        glDisable(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
        glBindTexture(GL_TEXTURE_2D, 0);
        glFinish();
        Px(407, 307, px);
        if (seen)
            Check("level 2 of 2 x 2 checkers: grey", px[0] > 100 && px[0] < 156 && px[1] > 100 && px[1] < 156);
        mglSwitchDisplay();
    }
    /* glReadPixels and glCopyTexSubImage2D read the bound FBO, not the
     * window (GLBench tex.fbo.pingpong on Hamiller, 2026-12-12): known
     * texels attached and nothing drawn read back as they went in -- on
     * the null card too, whose window reads zeros */
    {
        static GLubyte kt[64 * 64 * 4];
        GLubyte r4[4 * 4 * 4];
        GLuint t2;
        int i, ok;

        for (i = 0; i < 64 * 64; i++)
        {
            kt[4 * i] = (GLubyte) ((i % 64) * 4);
            kt[4 * i + 1] = (GLubyte) ((i / 64) * 4);
            kt[4 * i + 2] = 0x5a;
            kt[4 * i + 3] = (GLubyte) (0x80 + (i % 64));
        }
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, kt);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
        memset(r4, 0, sizeof(r4));
        glReadPixels(10, 20, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, r4);
        ok = 1;
        for (i = 0; i < 16; i++)
            if (r4[4 * i] != (GLubyte) ((10 + i % 4) * 4) || r4[4 * i + 1] != (GLubyte) ((20 + i / 4) * 4)
                || r4[4 * i + 2] != 0x5a || r4[4 * i + 3] != (GLubyte) (0x80 + 10 + i % 4))
                ok = 0;
        Check("glReadPixels reads the bound FBO's texels", ok);
        /* 4 x 4 of them into another texture, read back with that one attached */
        glGenTextures(1, &t2);
        glBindTexture(GL_TEXTURE_2D, t2);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 10, 20, 4, 4);
        glBindTexture(GL_TEXTURE_2D, 0);
        glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, t2, 0);
        memset(r4, 0, sizeof(r4));
        glReadPixels(0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, r4);
        ok = 1;
        for (i = 0; i < 16; i++)
            if (r4[4 * i] != (GLubyte) ((10 + i % 4) * 4) || r4[4 * i + 1] != (GLubyte) ((20 + i / 4) * 4)
                || r4[4 * i + 2] != 0x5a || r4[4 * i + 3] != (GLubyte) (0x80 + 10 + i % 4))
                ok = 0;
        Check("glCopyTexSubImage2D copies from the bound FBO", ok);
        glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, tex, 0);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
        glDeleteTextures(1, &t2);
        ErrCheck("reading the FBO", GL_NO_ERROR);
    }
    /* unsupported: a depth texture */
    glGenTextures(1, &dt);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_TEXTURE_2D, dt, 0);
    st = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT);
    Check("a depth texture attached: UNSUPPORTED", st == GL_FRAMEBUFFER_UNSUPPORTED_EXT);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    glDeleteFramebuffersEXT(1, &fb);
    glDeleteRenderbuffersEXT(1, &rb);
    glDeleteTextures(1, &tex);
    glDeleteTextures(1, &dt);
    ErrCheck("deleting them", GL_NO_ERROR);
}

/* M8 under programs (2026-12-27): the first draw after mglSwitchDisplay goes
 * into a framebuffer object, no glClear before it (one hides the fault: it
 * sends the state) -- by the fixed function, a fragment shader (R0 = the
 * primary colour), a vertex program (transform.vp) and both. Up to 0.76 the
 * programs' came out upside down. No depth is attached and GL_DEPTH_TEST is
 * on: nothing may be tested. One glBegin: red lower left, green lower right,
 * blue upper left, white upper right, the green one clockwise. Then a second
 * draw with nothing changed, the same with a scissor box and with back faces
 * culled, and the window again. */
struct Library *R200ShadersBase;

#ifndef GL_PRIMARY_COLOR_ARB
#define GL_PRIMARY_COLOR_ARB 0x8577
#endif

static const char *const prog_name[4] = { "fixed function", "fragment shader", "vertex program", "both" };

static void Programs(int k, int on)
{
    if (R200ShadersBase == NULL)
        return;
    if (k & 1)
    {
        if (on)
            r2sEnable(GL_FRAGMENT_SHADER_ATI);
        else
            r2sDisable(GL_FRAGMENT_SHADER_ATI);
    }
    if (k & 2)
    {
        if (on)
            r2sEnable(GL_VERTEX_PROGRAM_ARB);
        else
            r2sDisable(GL_VERTEX_PROGRAM_ARB);
    }
}

/* x0, y0 the lower left corner, 2 * d wide and high */
static void Four(float x0, float y0, float d)
{
    glBegin(GL_QUADS);
    glColor3f(1.0f, 0.0f, 0.0f);
    glVertex2f(x0, y0);
    glVertex2f(x0 + d, y0);
    glVertex2f(x0 + d, y0 + d);
    glVertex2f(x0, y0 + d);
    glColor3f(0.0f, 1.0f, 0.0f);
    glVertex2f(x0 + d, y0);
    glVertex2f(x0 + d, y0 + d);
    glVertex2f(x0 + d + d, y0 + d);
    glVertex2f(x0 + d + d, y0);
    glColor3f(0.0f, 0.0f, 1.0f);
    glVertex2f(x0, y0 + d);
    glVertex2f(x0 + d, y0 + d);
    glVertex2f(x0 + d, y0 + d + d);
    glVertex2f(x0, y0 + d + d);
    glColor3f(1.0f, 1.0f, 1.0f);
    glVertex2f(x0 + d, y0 + d);
    glVertex2f(x0 + d + d, y0 + d);
    glVertex2f(x0 + d + d, y0 + d + d);
    glVertex2f(x0 + d, y0 + d + d);
    glEnd();
}

static void CheckP(int k, const char *what, int ok)
{
    static char line[120];

    strcpy(line, prog_name[k]);
    strcat(line, ": ");
    strcat(line, what);
    Check(line, ok);
}

/* a frame ended, the texture black again, its framebuffer bound */
static void FreshFb(GLuint fb, GLuint tex)
{
    static GLubyte black[64 * 64 * 4];

    mglSwitchDisplay();
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, black);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
    glViewport(0, 0, 64, 64);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, 64.0, 0.0, 64.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

/* ... and by what does not come from the program's own glBegin (2026-12-27):
 * a display list (its polygons are drawn as arrays), one that changes the
 * viewport between its draws, one of lines (its glBegin is called again),
 * gluDisk directly and in a list, a list made and run at once. Each is the
 * first draw after mglSwitchDisplay; up to 0.76 all of them came out upside
 * down, or not at all with GL_DEPTH_TEST on (as here: no depth attached).
 * The last two with GL_BACK culled, by themselves: a wrong front face is not
 * an upside-down picture. */
#ifndef GL_POINT_SPRITE_ARB
#define GL_POINT_SPRITE_ARB             0x8861
#define GL_COORD_REPLACE_ARB            0x8862
#endif

#define FBL_WAYS    8
#define FBL_CULLED  6           /* from here on GL_BACK culled */
#define FBL_POINTS  4

static const char *const fbl_name[FBL_WAYS] = {
    "a list", "a list with its own glViewport", "a list of lines", "gluDisk", "a list with gluDisk",
    "a list made and run at once", "a list, GL_BACK culled: green goes", "gluDisk, GL_BACK culled: stays"
};

/* x, y, colour: bit 2 red, bit 1 green, bit 0 blue */
static const GLubyte fbl_at[FBL_WAYS][FBL_POINTS][3] = {
    { { 8, 8, 4 }, { 56, 8, 2 }, { 8, 56, 1 }, { 56, 56, 7 } },
    { { 4, 4, 4 }, { 4, 28, 1 }, { 36, 36, 1 }, { 4, 60, 0 } },
    { { 20, 8, 4 }, { 20, 56, 1 }, { 20, 20, 0 }, { 20, 44, 0 } },
    { { 20, 18, 4 }, { 20, 50, 1 }, { 48, 16, 0 }, { 48, 48, 0 } },
    { { 20, 18, 4 }, { 20, 50, 1 }, { 48, 16, 0 }, { 48, 48, 0 } },
    { { 8, 8, 4 }, { 56, 8, 2 }, { 8, 56, 1 }, { 56, 56, 7 } },
    { { 8, 8, 4 }, { 56, 8, 0 }, { 8, 56, 1 }, { 56, 56, 7 } },
    { { 20, 18, 4 }, { 20, 50, 1 }, { 48, 16, 0 }, { 48, 48, 0 } }
};

/* two of Four's, half as large: low on the left, and to the right 8 higher */
static void TwoViews(void)
{
    glViewport(0, 0, 32, 32);
    Four(0.0f, 0.0f, 32.0f);
    glViewport(32, 8, 32, 32);
    Four(0.0f, 0.0f, 32.0f);
    glViewport(0, 0, 64, 64);
}

static void TwoLines(void)
{
    glBegin(GL_LINES);
    glColor3f(1.0f, 0.0f, 0.0f);
    glVertex2f(2.5f, 8.5f);
    glVertex2f(60.5f, 8.5f);
    glColor3f(0.0f, 0.0f, 1.0f);
    glVertex2f(2.5f, 56.5f);
    glVertex2f(60.5f, 56.5f);
    glEnd();
}

/* red low, blue high */
static void TwoDisks(GLUquadricObj *q)
{
    glPushMatrix();
    glTranslatef(16.0f, 16.0f, 0.0f);
    glColor3f(1.0f, 0.0f, 0.0f);
    gluDisk(q, 0.0, 12.0, 8, 1);
    glTranslatef(0.0f, 32.0f, 0.0f);
    glColor3f(0.0f, 0.0f, 1.0f);
    gluDisk(q, 0.0, 12.0, 8, 1);
    glPopMatrix();
}

/* 16 pixels wide, a place low on the left, one higher on the right */
static void TwoSprites(void)
{
    glBegin(GL_POINTS);
    glColor3f(1.0f, 1.0f, 1.0f);
    glVertex2f(16.0f, 16.0f);
    glVertex2f(48.0f, 40.0f);
    glEnd();
}

static GLuint FbLists(GLUquadricObj *q)
{
    GLuint l;

    l = glGenLists(6);
    glNewList(l, GL_COMPILE);
    Four(0.0f, 0.0f, 32.0f);
    glEndList();
    glNewList(l + 1, GL_COMPILE);
    TwoViews();
    glEndList();
    glNewList(l + 2, GL_COMPILE);
    TwoLines();
    glEndList();
    glNewList(l + 3, GL_COMPILE);
    TwoDisks(q);
    glEndList();
    glNewList(l + 4, GL_COMPILE);
    TwoSprites();
    glEndList();
    ErrCheck("the lists made", GL_NO_ERROR);
    return l;
}

/* k: Programs' kind, already on */
static void ListsFb(int k, GLuint fb, GLuint tex, GLuint l, GLUquadricObj *q, int seen)
{
    GLubyte px[4];
    int way, i, c, ok;

    for (way = 0; way < FBL_WAYS; way++)
    {
        if (way >= FBL_CULLED)
            glEnable(GL_CULL_FACE);
        FreshFb(fb, tex);
        switch (way)
        {
            case 0:
            case 6:  glCallList(l); break;
            case 1:  glCallList(l + 1); break;
            case 2:  glCallList(l + 2); break;
            case 3:
            case 7:  TwoDisks(q); break;
            case 4:  glCallList(l + 3); break;
            default:
                glNewList(l + 5, GL_COMPILE_AND_EXECUTE);
                Four(0.0f, 0.0f, 32.0f);
                glEndList();
                break;
        }
        glDisable(GL_CULL_FACE);
        ok = 1;
        for (i = 0; i < FBL_POINTS; i++)
        {
            Px(fbl_at[way][i][0], fbl_at[way][i][1], px);
            c = fbl_at[way][i][2];
            if (!Is(px, c & 4, c & 2, c & 1))
            {
                ok = 0;
                if (seen)
                    Printf("    (%ld, %ld) is %ld %ld %ld\n", (LONG) fbl_at[way][i][0], (LONG) fbl_at[way][i][1],
                           (LONG) px[0], (LONG) px[1], (LONG) px[2]);
            }
        }
        if (seen)
            CheckP(k, fbl_name[way], ok);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    }
    /* the list into the window behind them: as it always was */
    glViewport(100, 100, 64, 64);
    glDisable(GL_DEPTH_TEST);
    glClear(GL_COLOR_BUFFER_BIT);
    glCallList(l);
    glFinish();
    Px(108, 108, px);
    ok = Is(px, 1, 0, 0);
    Px(108, 156, px);
    ok = ok && Is(px, 0, 0, 1);
    if (seen)
        CheckP(k, "the list into the window again", ok);
    glEnable(GL_DEPTH_TEST);
}

/* Culling, in the window (as it always was) and in the FBO, where up to 0.76
 * nothing was left with either face culled: the TCL dropped one, the setup
 * engine the other. Four's red is counterclockwise, its green clockwise. */
static void CullFb(int k, GLuint fb, GLuint tex, int seen)
{
    GLubyte a[4], b[4];
    int in_fb, cw, front, at, red, ok;

    for (in_fb = 0; in_fb < 2; in_fb++)
    {
        ok = 1;
        for (cw = 0; cw < 2; cw++)
            for (front = 0; front < 2; front++)
            {
                FreshFb(fb, tex);
                if (!in_fb)
                {
                    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
                    glViewport(100, 100, 64, 64);
                    glDisable(GL_DEPTH_TEST);
                    glClear(GL_COLOR_BUFFER_BIT);
                }
                glFrontFace(cw ? GL_CW : GL_CCW);
                glCullFace(front ? GL_FRONT : GL_BACK);
                glEnable(GL_CULL_FACE);
                Four(0.0f, 0.0f, 32.0f);
                glDisable(GL_CULL_FACE);
                at = in_fb ? 0 : 100;
                Px(at + 8, at + 8, a);
                Px(at + 56, at + 8, b);
                red = cw == front;
                if (!Is(a, red, 0, 0) || !Is(b, 0, !red, 0))
                {
                    ok = 0;
                    if (seen)
                        Printf("    %s, %s culled: red %s, green %s\n", (LONG) (cw ? "GL_CW" : "GL_CCW"),
                               (LONG) (front ? "GL_FRONT" : "GL_BACK"), (LONG) (Is(a, 1, 0, 0) ? "drawn" : "not"),
                               (LONG) (Is(b, 0, 1, 0) ? "drawn" : "not"));
                }
                glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
                glEnable(GL_DEPTH_TEST);
            }
        if (seen)
            CheckP(k, in_fb ? "GL_BACK and GL_FRONT culled in the FBO" : "GL_BACK and GL_FRONT culled in the window",
                   ok);
    }
    glFrontFace(GL_CCW);
    glCullFace(GL_BACK);
}

/* Two-sided lighting: a front face glows red, a back face blue. The TCL
 * tells them apart by the bit it culls by. */
static void TwoSidedFb(GLuint fb, GLuint tex, int seen)
{
    static const GLfloat black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    static const GLfloat red[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
    static const GLfloat blue[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
    static const GLfloat ambient[4] = { 0.2f, 0.2f, 0.2f, 1.0f };
    static const GLfloat diffuse[4] = { 0.8f, 0.8f, 0.8f, 1.0f };
    GLubyte a[4], b[4];
    int in_fb, cw, at, ok;

    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, black);
    glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, black);
    glMaterialfv(GL_FRONT, GL_EMISSION, red);
    glMaterialfv(GL_BACK, GL_EMISSION, blue);
    glLightModelf(GL_LIGHT_MODEL_TWO_SIDE, 1.0f);
    glNormal3f(0.0f, 0.0f, 1.0f);
    for (in_fb = 0; in_fb < 2; in_fb++)
    {
        ok = 1;
        for (cw = 0; cw < 2; cw++)
        {
            FreshFb(fb, tex);
            if (!in_fb)
            {
                glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
                glViewport(100, 100, 64, 64);
                glDisable(GL_DEPTH_TEST);
                glClear(GL_COLOR_BUFFER_BIT);
            }
            glFrontFace(cw ? GL_CW : GL_CCW);
            glEnable(GL_LIGHTING);
            Four(0.0f, 0.0f, 32.0f);
            glDisable(GL_LIGHTING);
            at = in_fb ? 0 : 100;
            Px(at + 8, at + 8, a);
            Px(at + 56, at + 8, b);
            if (!Is(a, !cw, 0, cw) || !Is(b, cw, 0, !cw))
            {
                ok = 0;
                if (seen)
                    Printf("    %s: the counterclockwise one %ld %ld %ld, the clockwise one %ld %ld %ld\n",
                           (LONG) (cw ? "GL_CW" : "GL_CCW"), (LONG) a[0], (LONG) a[1], (LONG) a[2],
                           (LONG) b[0], (LONG) b[1], (LONG) b[2]);
            }
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
            glEnable(GL_DEPTH_TEST);
        }
        if (seen)
            Check(in_fb ? "two-sided lighting in the FBO" : "two-sided lighting in the window", ok);
    }
    glFrontFace(GL_CCW);
    glLightModelf(GL_LIGHT_MODEL_TWO_SIDE, 0.0f);
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, ambient);
    glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, diffuse);
    glMaterialfv(GL_FRONT_AND_BACK, GL_EMISSION, black);
    ErrCheck("two-sided lighting", GL_NO_ERROR);
}

/* a list of point sprites: where and what the same points drawn directly are */
static void SpritesFb(GLuint fb, GLuint tex, GLuint l, int seen)
{
    static const GLubyte quarters[2 * 2 * 4] = {
        255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255
    };
    static const GLubyte at[10][2] = {
        { 12, 12 }, { 20, 12 }, { 12, 20 }, { 20, 20 }, { 44, 36 }, { 52, 36 }, { 44, 44 }, { 52, 44 },
        { 16, 48 }, { 48, 20 }
    };
    GLubyte a[10][4], b[10][4];
    GLuint t;
    const char *ext;
    int i, ok;

    ext = (const char *) glGetString(GL_EXTENSIONS);
    if (ext == NULL || strstr(ext, "GL_ARB_point_sprite") == NULL)
    {
        PutStr("  (no GL_ARB_point_sprite: the list of sprites left out)\n");
        return;
    }
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, quarters);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glTexEnvi(GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, GL_TRUE);
    glPointSize(16.0f);
    for (i = 0; i < 2; i++)
    {
        FreshFb(fb, tex);
        glBindTexture(GL_TEXTURE_2D, t);
        glEnable(GL_TEXTURE_2D);
        glEnable(GL_POINT_SPRITE_ARB);
        if (i == 0)
            TwoSprites();
        else
            glCallList(l + 4);
        glDisable(GL_POINT_SPRITE_ARB);
        glDisable(GL_TEXTURE_2D);
        for (ok = 0; ok < 10; ok++)
            Px(at[ok][0], at[ok][1], (i == 0) ? a[ok] : b[ok]);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    }
    glPointSize(1.0f);
    glTexEnvi(GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, GL_FALSE);
    glBindTexture(GL_TEXTURE_2D, 0);
    glDeleteTextures(1, &t);
    if (seen)
    {
        ok = 1;
        for (i = 0; i < 8; i++)
            if ((a[i][0] | a[i][1] | a[i][2]) == 0)
                ok = 0;
        Check("sprites drawn directly are where they belong", ok && Is(a[8], 0, 0, 0) && Is(a[9], 0, 0, 0));
        ok = 1;
        for (i = 0; i < 10; i++)
            if (!Same(a[i], b[i]))
                ok = 0;
        Check("a list of sprites: the same picture", ok);
    }
    ErrCheck("sprites into the FBO", GL_NO_ERROR);
}

static void CaseM8Prog(void)
{
    static const GLubyte blank[64 * 64 * 4];
    GLuint tex, fb, vp, fs, l;
    GLubyte a[4], b[4], d[4], e[4];
    GLUquadricObj *q;
    GLenum err;
    int k, seen;

    PutStr("GLV31 M8: programs drawing into a framebuffer object first in a frame\n");
    glGetError();
    vp = fs = 0;
    R200ShadersBase = OpenLibrary((STRPTR) R200SHADERS_NAME, R200SHADERS_VERSION);
    if (R200ShadersBase == NULL)
        PutStr("  (no r200shaders.library, or not this RadeonGL's: the fixed function only)\n");
    else
    {
        r2sGenProgramsARB(1, &vp);
        r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, vp);
        r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, (LONG) sizeof(vp_transform),
                            vp_transform);
        fs = r2sGenFragmentShadersATI(1);
        r2sBindFragmentShaderATI(fs);
        r2sBeginFragmentShaderATI();
        r2sColorFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE, GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
        r2sAlphaFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
        r2sEndFragmentShaderATI();
        ErrCheck("the program and the shader made", GL_NO_ERROR);
    }
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, blank);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffersEXT(1, &fb);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, tex, 0);
    err = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT);
    Check("RGBA8 alone: COMPLETE", err == GL_FRAMEBUFFER_COMPLETE_EXT);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glFrontFace(GL_CCW);
    glCullFace(GL_BACK);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    q = gluNewQuadric();
    Check("gluNewQuadric", q != NULL);
    l = FbLists(q);                     /* (NULL: gluDisk does nothing, and its checks say so) */
    seen = 0;
    for (k = 0; k < 4; k++)
    {
        if (k != 0 && R200ShadersBase == NULL)
            break;
        /* the frame's first draw, and one with nothing changed behind it:
         * small, low in the middle */
        Programs(k, 1);
        FreshFb(fb, tex);
        Four(0.0f, 0.0f, 32.0f);
        Four(24.0f, 4.0f, 8.0f);
        Px(8, 8, a);
        Px(56, 8, b);
        Px(8, 56, d);
        Px(56, 56, e);
        if (k == 0)
            seen = a[0] | a[1] | a[2] | d[0] | d[1] | d[2];
        if (seen)
        {
            CheckP(k, "first draw into the FBO upright, t 0 is GL's y 0",
                   Is(a, 1, 0, 0) && Is(b, 0, 1, 0) && Is(d, 0, 0, 1) && Is(e, 1, 1, 1));
            if (!Is(a, 1, 0, 0) && Is(a, 0, 0, 1) && Is(d, 1, 0, 0))
                PutStr("    (upside down)\n");
        }
        Px(28, 8, a);
        Px(36, 8, b);
        Px(28, 16, d);
        Px(36, 16, e);
        if (seen)
            CheckP(k, "a second draw upright",
                   Is(a, 1, 0, 0) && Is(b, 0, 1, 0) && Is(d, 0, 0, 1) && Is(e, 1, 1, 1));
        /* the texture on the screen, by the fixed function */
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
        Programs(k, 0);
        glDisable(GL_DEPTH_TEST);
        glViewport(0, 0, W, H);
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(0.0, (GLdouble) W, 0.0, (GLdouble) H, -1.0, 1.0);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindTexture(GL_TEXTURE_2D, tex);
        glEnable(GL_TEXTURE_2D);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        glBegin(GL_QUADS);
        glTexCoord2f(0.0f, 0.0f); glVertex2f(400.0f, 300.0f);
        glTexCoord2f(1.0f, 0.0f); glVertex2f(464.0f, 300.0f);
        glTexCoord2f(1.0f, 1.0f); glVertex2f(464.0f, 364.0f);
        glTexCoord2f(0.0f, 1.0f); glVertex2f(400.0f, 364.0f);
        glEnd();
        glDisable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, 0);
        /* and the same draw into the window, by the program */
        Programs(k, 1);
        Four(100.0f, 100.0f, 32.0f);
        glFinish();
        if (seen)
        {
            Px(408, 308, a);
            Px(408, 356, d);
            CheckP(k, "the texture on the screen: t 0 red, t 1 blue", Is(a, 1, 0, 0) && Is(d, 0, 0, 1));
            Px(108, 108, a);
            Px(156, 108, b);
            Px(108, 156, d);
            CheckP(k, "the window again: red low, blue high",
                   Is(a, 1, 0, 0) && Is(b, 0, 1, 0) && Is(d, 0, 0, 1));
        }
        glEnable(GL_DEPTH_TEST);
        /* a scissor box low in it, as a frame's first draw */
        glEnable(GL_SCISSOR_TEST);
        glScissor(4, 4, 56, 20);
        FreshFb(fb, tex);
        Four(0.0f, 0.0f, 32.0f);
        Px(8, 8, a);
        Px(8, 40, b);
        Px(8, 1, d);
        glDisable(GL_SCISSOR_TEST);
        if (seen)
            CheckP(k, "a scissor box low in the FBO", Is(a, 1, 0, 0) && Is(b, 0, 0, 0) && Is(d, 0, 0, 0));
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
        /* back faces culled: the green one goes, the red one stays */
        glEnable(GL_CULL_FACE);
        FreshFb(fb, tex);
        Four(0.0f, 0.0f, 32.0f);
        Px(8, 8, a);
        Px(56, 8, b);
        glDisable(GL_CULL_FACE);
        if (seen)
            CheckP(k, "GL_BACK culled: red stays, green goes", Is(a, 1, 0, 0) && Is(b, 0, 0, 0));
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
        ListsFb(k, fb, tex, l, q, seen);
        CullFb(k, fb, tex, seen);
        Programs(k, 0);
        if (k == 0)
        {
            TwoSidedFb(fb, tex, seen);
            SpritesFb(fb, tex, l, seen);
        }
        ErrCheck(prog_name[k], GL_NO_ERROR);
    }
    if (!seen)
        PutStr("  (no pixels read back: the null card -- GL errors only)\n");
    glDisable(GL_DEPTH_TEST);
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (GLdouble) W, 0.0, (GLdouble) H, -1.0, 1.0);
    glDeleteLists(l, 6);
    if (q != NULL)
        gluDeleteQuadric(q);
    glDeleteFramebuffersEXT(1, &fb);
    glDeleteTextures(1, &tex);
    if (R200ShadersBase != NULL)
    {
        r2sBindFragmentShaderATI(0);
        r2sDeleteFragmentShaderATI(fs);
        r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, 0);
        r2sDeleteProgramsARB(1, &vp);
        CloseLibrary(R200ShadersBase);
        R200ShadersBase = NULL;
    }
    ErrCheck("the end of the case", GL_NO_ERROR);
    mglSwitchDisplay();
}

/* M9: vertex blending and the matrix palette. MODELVIEW (the identity),
 * MODELVIEW1 = T(100, 0), MODELVIEW2 = T(0, 80), MODELVIEW3 = T(-60, 0);
 * 20 x 20 quads whose blended place the CPU knows: two units at 0.5/0.5
 * (+50, 0), GL_WEIGHT_SUM_UNITY_ARB with one weight 0.25 (+75, 0), three
 * units 0.5/0.25/0.25 (+25, +20), four at 0.25 each (+10, +20), an array
 * draw with a weight array (+50, 0), the palette's matrix 1 = T(0, -100);
 * each checked inside its blended place and at its own. Then blending off:
 * a quad at its own place again (the table's slots back). */
static void Quad9(float x, float y)
{
    glBegin(GL_QUADS);
    glVertex2f(x, y);
    glVertex2f(x + 20.0f, y);
    glVertex2f(x + 20.0f, y + 20.0f);
    glVertex2f(x, y + 20.0f);
    glEnd();
}

static void Blend9(const char *what, int x, int y, int dx, int dy, int r, int g, int b, int seen)
{
    GLubyte px[4];
    char line[96];

    if (!seen)
        return;
    Px(x + dx + 10, y + dy + 10, px);
    sprintf(line, "%s: at its blended place", what);
    Check(line, Is(px, r, g, b));
    Px(x + 3, y + 3, px);
    sprintf(line, "%s: not at its own", what);
    Check(line, Is(px, 0, 0, 0) || (dx == 0 && dy == 0));
}

static void CaseM9(void)
{
    static const GLfloat va[8] = { 200, 330, 220, 330, 220, 350, 200, 350 };
    static const GLfloat wa[8] = { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
    GLfloat w[4];
    GLubyte ix[1];
    GLubyte px[4];
    GLint n;
    int seen;
    const char *ext;

    PutStr("GLV31 M9: vertex blending, the matrix palette\n");
    ext = (const char *) glGetString(GL_EXTENSIONS);
    Check("GL_ARB_vertex_blend listed", ext != NULL && strstr(ext, "GL_ARB_vertex_blend") != NULL);
    Check("GL_ARB_matrix_palette listed", ext != NULL && strstr(ext, "GL_ARB_matrix_palette") != NULL);
    glGetError();
    n = 0;
    glGetIntegerv(GL_MAX_VERTEX_UNITS_ARB, &n);
    Check("GL_MAX_VERTEX_UNITS_ARB 4", n == 4);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (GLdouble) W, 0.0, (GLdouble) H, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW1_ARB);
    n = 0;
    glGetIntegerv(GL_MATRIX_MODE, &n);
    Check("GL_MATRIX_MODE says MODELVIEW1", n == GL_MODELVIEW1_ARB);
    glLoadIdentity();
    glTranslatef(100.0f, 0.0f, 0.0f);
    glMatrixMode(GL_MODELVIEW2_ARB);
    glLoadIdentity();
    glTranslatef(0.0f, 80.0f, 0.0f);
    glMatrixMode(GL_MODELVIEW3_ARB);
    glLoadIdentity();
    glTranslatef(-60.0f, 0.0f, 0.0f);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    ErrCheck("MODELVIEW1..3 set", GL_NO_ERROR);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_VERTEX_BLEND_ARB);
    /* two units, 0.5 each */
    glVertexBlendARB(2);
    w[0] = w[1] = 0.5f;
    glWeightfvARB(2, w);
    glColor3f(1.0f, 0.0f, 0.0f);
    Quad9(200.0f, 200.0f);
    /* SUM_UNITY: 0.25 given, 0.75 the rest */
    glEnable(GL_WEIGHT_SUM_UNITY_ARB);
    w[0] = 0.25f;
    glWeightfvARB(1, w);
    glColor3f(0.0f, 1.0f, 0.0f);
    Quad9(200.0f, 260.0f);
    glDisable(GL_WEIGHT_SUM_UNITY_ARB);
    /* three units */
    glVertexBlendARB(3);
    w[0] = 0.5f;
    w[1] = w[2] = 0.25f;
    glWeightfvARB(3, w);
    glColor3f(0.0f, 0.0f, 1.0f);
    Quad9(300.0f, 100.0f);
    /* four units */
    glVertexBlendARB(4);
    w[0] = w[1] = w[2] = w[3] = 0.25f;
    glWeightfvARB(4, w);
    glColor3f(1.0f, 1.0f, 0.0f);
    Quad9(400.0f, 100.0f);
    ErrCheck("immediate blended quads", GL_NO_ERROR);
    /* an array draw, the weights from an array */
    glVertexBlendARB(2);
    glVertexPointer(2, GL_FLOAT, 0, va);
    glEnableClientState(GL_VERTEX_ARRAY);
    glWeightPointerARB(2, GL_FLOAT, 0, wa);
    glEnableClientState(GL_WEIGHT_ARRAY_ARB);
    Check("glIsEnabled(GL_WEIGHT_ARRAY_ARB)", glIsEnabled(GL_WEIGHT_ARRAY_ARB) == GL_TRUE);
    glColor3f(0.0f, 1.0f, 1.0f);
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
    glDisableClientState(GL_WEIGHT_ARRAY_ARB);
    glDisableClientState(GL_VERTEX_ARRAY);
    ErrCheck("an array draw with weights", GL_NO_ERROR);
    /* the palette: unit 0 at matrix 1 = T(0, -100) */
    glEnable(GL_MATRIX_PALETTE_ARB);
    glCurrentPaletteMatrixARB(1);
    glMatrixMode(GL_MATRIX_PALETTE_ARB);
    glLoadIdentity();
    glTranslatef(0.0f, -100.0f, 0.0f);
    glMatrixMode(GL_MODELVIEW);
    glVertexBlendARB(1);
    w[0] = 1.0f;
    glWeightfvARB(1, w);
    ix[0] = 1;
    glMatrixIndexubvARB(1, ix);
    glColor3f(1.0f, 1.0f, 1.0f);
    Quad9(500.0f, 300.0f);
    glDisable(GL_MATRIX_PALETTE_ARB);
    ErrCheck("a palette quad", GL_NO_ERROR);
    /* the errors */
    glVertexBlendARB(0);
    ErrCheck("glVertexBlendARB(0)", GL_INVALID_VALUE);
    glWeightfvARB(5, w);
    ErrCheck("glWeightfvARB(5)", GL_INVALID_VALUE);
    glMatrixMode(GL_MODELVIEW2_ARB + 2);
    ErrCheck("glMatrixMode(MODELVIEW4)", GL_INVALID_ENUM);
    /* off: at its own place again */
    glDisable(GL_VERTEX_BLEND_ARB);
    glColor3f(1.0f, 0.0f, 1.0f);
    Quad9(100.0f, 400.0f);
    glColor3f(1.0f, 1.0f, 1.0f);
    glFinish();
    Px(260, 210, px);
    seen = px[0] | px[1] | px[2];
    if (!seen)
        PutStr("  (no pixels read back: the null card -- GL errors only)\n");
    Blend9("two units", 200, 200, 50, 0, 1, 0, 0, seen);
    Blend9("SUM_UNITY, one weight", 200, 260, 75, 0, 0, 1, 0, seen);
    Blend9("three units", 300, 100, 25, 20, 0, 0, 1, seen);
    Blend9("four units", 400, 100, 10, 20, 1, 1, 0, seen);
    Blend9("weight array", 200, 330, 50, 0, 0, 1, 1, seen);
    Blend9("palette matrix 1", 500, 300, 0, -100, 1, 1, 1, seen);
    Blend9("blending off", 100, 400, 0, 0, 1, 0, 1, seen);
    mglSwitchDisplay();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
}

/* 2026-12-23: M9 in display lists, in polygon modes, and r after
 * glTexCoord2f. A list records the weights and the indices (compiled only:
 * the current ones stay), its replay blends -- the plain list too, whose
 * geometry is kept as arrays; four indices with GL_WEIGHT_SUM_UNITY_ARB;
 * MODELVIEW1 = the mirror x' = 640 - x for the culling by blended corners;
 * a cube map's r from an earlier glTexCoord3f gone after glTexCoord2f. */
static int Weight0Is(float want)
{
    GLfloat w[32];
    int i;

    for (i = 0; i < 32; i++)
        w[i] = -1.0f;
    glGetFloatv(GL_CURRENT_WEIGHT_ARB, w);
    return w[0] > want - 0.01f && w[0] < want + 0.01f;
}

static void CaseLists(void)
{
    static GLubyte face[4 * 4 * 3];
    GLubyte ub[4];
    GLfloat w[4];
    GLubyte px[4];
    GLubyte ix[4];
    GLuint l, tex;
    int seen, f, i;

    PutStr("GLV31 lists, polygon modes, r (2026-12-23)\n");
    glGetError();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (GLdouble) W, 0.0, (GLdouble) H, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW1_ARB);
    glLoadIdentity();
    glTranslatef(100.0f, 0.0f, 0.0f);
    glMatrixMode(GL_MATRIX_PALETTE_ARB);
    glCurrentPaletteMatrixARB(1);
    glLoadIdentity();
    glTranslatef(0.0f, 100.0f, 0.0f);
    glCurrentPaletteMatrixARB(0);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_TEXTURE_2D);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_VERTEX_BLEND_ARB);
    glVertexBlendARB(2);
    w[0] = 1.0f;
    w[1] = 0.0f;
    glWeightfvARB(2, w);
    l = glGenLists(4);
    /* weights as bytes inside the block */
    ub[0] = 0;
    ub[1] = 255;
    glNewList(l, GL_COMPILE);
    glColor3f(1.0f, 0.0f, 0.0f);
    glBegin(GL_QUADS);
    glWeightubvARB(2, ub);
    glVertex2f(100.0f, 100.0f);
    glVertex2f(120.0f, 100.0f);
    glVertex2f(120.0f, 120.0f);
    glVertex2f(100.0f, 120.0f);
    glEnd();
    glEndList();
    Check("GL_COMPILE leaves the current weights", Weight0Is(1.0f));
    /* no weight call inside: a plain list, kept as arrays */
    glNewList(l + 1, GL_COMPILE);
    glColor3f(0.0f, 1.0f, 0.0f);
    Quad9(100.0f, 160.0f);
    glEndList();
    /* made and run at once */
    w[0] = 0.5f;
    w[1] = 0.5f;
    glNewList(l + 2, GL_COMPILE_AND_EXECUTE);
    glWeightfvARB(2, w);
    glColor3f(0.0f, 0.0f, 1.0f);
    Quad9(100.0f, 220.0f);
    glEndList();
    Check("GL_COMPILE_AND_EXECUTE sets the weights", Weight0Is(0.5f));
    glCallList(l);
    Check("glCallList sets the weights", Weight0Is(0.0f));
    glCallList(l + 1);
    ErrCheck("blended lists", GL_NO_ERROR);
    /* the palette: indices in a list, four of them with SUM_UNITY */
    glEnable(GL_MATRIX_PALETTE_ARB);
    glEnable(GL_WEIGHT_SUM_UNITY_ARB);
    glVertexBlendARB(4);
    ix[0] = 0;
    ix[1] = 1;
    ix[2] = ix[3] = 0;
    w[0] = w[2] = 0.0f;
    w[1] = 1.0f;
    glNewList(l + 3, GL_COMPILE);
    glWeightfvARB(3, w);
    glMatrixIndexubvARB(4, ix);
    glColor3f(1.0f, 1.0f, 0.0f);
    Quad9(100.0f, 280.0f);
    glEndList();
    glCallList(l + 3);
    ErrCheck("a palette list, four indices with SUM_UNITY", GL_NO_ERROR);
    glDisable(GL_MATRIX_PALETTE_ARB);
    glDisable(GL_WEIGHT_SUM_UNITY_ARB);

    /* polygon mode GL_LINE: the turned quad culled, the other's edge drawn, its middle not */
    glVertexBlendARB(2);
    glMatrixMode(GL_MODELVIEW1_ARB);
    glLoadIdentity();
    glTranslatef(640.0f, 0.0f, 0.0f);
    glScalef(-1.0f, 1.0f, 1.0f);
    glMatrixMode(GL_MODELVIEW);
    glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glColor3f(1.0f, 1.0f, 1.0f);
    w[0] = 1.0f;
    w[1] = 0.0f;
    glWeightfvARB(2, w);
    Quad9(400.5f, 100.5f);
    w[0] = 0.0f;
    w[1] = 1.0f;
    glWeightfvARB(2, w);
    Quad9(400.5f, 160.5f);              /* at 219.5 .. 239.5, clockwise */
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glDisable(GL_CULL_FACE);
    glDisable(GL_VERTEX_BLEND_ARB);
    ErrCheck("blended quads as lines", GL_NO_ERROR);

    /* r: +X red, the other faces blue */
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_CUBE_MAP, tex);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    for (f = 0; f < 6; f++)
    {
        for (i = 0; i < 16; i++)
        {
            face[i * 3] = (f == 0) ? 255 : 0;
            face[i * 3 + 1] = 0;
            face[i * 3 + 2] = (f == 0) ? 0 : 255;
        }
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGB, 4, 4, 0, GL_RGB, GL_UNSIGNED_BYTE, face);
    }
    glNewList(l + 1, GL_COMPILE);
    glTexCoord2f(1.0f, 0.0f);
    Quad9(400.0f, 280.0f);
    glEndList();
    glEnable(GL_TEXTURE_CUBE_MAP);
    glTexCoord3f(0.0f, 0.0f, 5.0f);
    Quad9(400.0f, 220.0f);              /* +Z: blue */
    glTexCoord2f(1.0f, 0.0f);
    Quad9(440.0f, 220.0f);              /* +X: red */
    glTexCoord3f(0.0f, 0.0f, 5.0f);
    glMultiTexCoord2fARB(GL_TEXTURE0_ARB, 1.0f, 0.0f);
    Quad9(480.0f, 220.0f);
    glTexCoord3f(0.0f, 0.0f, 5.0f);
    glCallList(l + 1);
    glDisable(GL_TEXTURE_CUBE_MAP);
    glDeleteTextures(1, &tex);
    glDeleteLists(l, 4);
    ErrCheck("cube map quads", GL_NO_ERROR);
    glFinish();
    Px(410, 230, px);
    seen = px[0] | px[1] | px[2];
    if (!seen)
        PutStr("  (no pixels read back: the null card -- GL errors and state only)\n");
    Blend9("a list with weights inside", 100, 100, 100, 0, 1, 0, 0, seen);
    Blend9("a plain list, blended", 100, 160, 100, 0, 0, 1, 0, seen);
    Blend9("GL_COMPILE_AND_EXECUTE", 100, 220, 50, 0, 0, 0, 1, seen);
    Blend9("a palette list", 100, 280, 0, 100, 1, 1, 0, seen);
    if (seen)
    {
        Px(410, 100, px);
        Check("lines: the bottom edge drawn", Is(px, 1, 1, 1));
        Px(410, 110, px);
        Check("lines: the middle not", Is(px, 0, 0, 0));
        Px(229, 160, px);
        Check("lines: the turned quad culled", Is(px, 0, 0, 0));
        Px(410, 170, px);
        Check("lines: nothing at its own place", Is(px, 0, 0, 0));
        Px(410, 230, px);
        Check("glTexCoord3f(0, 0, 5): +Z", Is(px, 0, 0, 1));
        Px(450, 230, px);
        Check("glTexCoord2f after it: +X", Is(px, 1, 0, 0));
        Px(490, 230, px);
        Check("glMultiTexCoord2f after it: +X", Is(px, 1, 0, 0));
        Px(410, 290, px);
        Check("glTexCoord2f in a list after it: +X", Is(px, 1, 0, 0));
    }
    mglSwitchDisplay();
    glMatrixMode(GL_MODELVIEW1_ARB);
    glLoadIdentity();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
}

/* M10: the accumulation buffer -- cleared to red 0.25, a red frame x 0.5,
 * a green one x 0.25, all x 0.5, 0.25 added: (0.625, 0.375, 0.25); returned
 * x 1 into the left half and x 2 into the right (red clamped), each half by
 * the scissor box -- GLBench fill.accum's numbers */
static void CaseM10(void)
{
    GLubyte px[4];
    GLint bits;
    int seen;

    PutStr("GLV31 M10: the accumulation buffer\n");
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (GLdouble) W, 0.0, (GLdouble) H, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_DEPTH_TEST);
    glGetError();
    bits = 0;
    glGetIntegerv(GL_ACCUM_RED_BITS, &bits);
    Check("GL_ACCUM_RED_BITS 16", bits == 16);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(100, 100, 64, 64);
    glClearAccum(0.25f, 0.0f, 0.0f, 0.0f);
    glClear(GL_ACCUM_BUFFER_BIT);
    glColor3f(1.0f, 0.0f, 0.0f);
    Rect4(100.0f, 100.0f, 64.0f, 64.0f);
    glAccum(GL_ACCUM, 0.5f);
    glColor3f(0.0f, 1.0f, 0.0f);
    Rect4(100.0f, 100.0f, 64.0f, 64.0f);
    glAccum(GL_ACCUM, 0.25f);
    glAccum(GL_MULT, 0.5f);
    glAccum(GL_ADD, 0.25f);
    glScissor(100, 100, 32, 64);
    glAccum(GL_RETURN, 1.0f);
    glScissor(132, 100, 32, 64);
    glAccum(GL_RETURN, 2.0f);
    glDisable(GL_SCISSOR_TEST);
    glClearAccum(0.0f, 0.0f, 0.0f, 0.0f);
    ErrCheck("glClearAccum, glAccum (all five)", GL_NO_ERROR);
    glAccum(0x1234, 1.0f);
    ErrCheck("glAccum(0x1234): GL_INVALID_ENUM", GL_INVALID_ENUM);
    glFinish();
    Px(116, 132, px);
    seen = px[0] | px[1] | px[2];
    if (!seen)
        PutStr("  (no pixels read back: the null card -- GL errors only)\n");
    else
    {
        Check("x 1: (0.625, 0.375, 0.25)", px[0] > 141 && px[0] < 178 && px[1] > 77 && px[1] < 114
                                          && px[2] > 45 && px[2] < 83);
        Px(148, 132, px);
        Check("x 2: (1, 0.75, 0.5), red clamped", px[0] > 236 && px[1] > 173 && px[1] < 210
                                                  && px[2] > 109 && px[2] < 146);
    }
    mglSwitchDisplay();
}

/* M6: a 3D texture, 4 x 4 x 4, slices red, green, blue, white: each slice
 * at its r (nearest), linear filtering between slices 0 and 1, slice 2
 * replaced by glTexSubImage3D */
static void Quad3(float x, float r)
{
    glBegin(GL_QUADS);
    glTexCoord3f(0.0f, 0.0f, r);
    glVertex2f(x, 300.0f);
    glTexCoord3f(1.0f, 0.0f, r);
    glVertex2f(x + 32.0f, 300.0f);
    glTexCoord3f(1.0f, 1.0f, r);
    glVertex2f(x + 32.0f, 332.0f);
    glTexCoord3f(0.0f, 1.0f, r);
    glVertex2f(x, 332.0f);
    glEnd();
}

static void CaseM6(void)
{
    static const GLubyte col[4][3] = { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 255, 255 } };
    static GLubyte img[4 * 4 * 4 * 4], yel[4 * 4 * 4];
    GLubyte px[4];
    GLint mx, n;
    GLuint tex;
    GLboolean on;
    int i, k, seen;

    PutStr("GLV31 M6: 3D textures\n");
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (GLdouble) W, 0.0, (GLdouble) H, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glGetError();
    for (k = 0; k < 4; k++)
        for (i = 0; i < 16; i++)
        {
            img[(k * 16 + i) * 4] = col[k][0];
            img[(k * 16 + i) * 4 + 1] = col[k][1];
            img[(k * 16 + i) * 4 + 2] = col[k][2];
            img[(k * 16 + i) * 4 + 3] = 255;
        }
    for (i = 0; i < 16; i++)
    {
        yel[4 * i] = 255; yel[4 * i + 1] = 255; yel[4 * i + 2] = 0; yel[4 * i + 3] = 255;
    }
    mx = 0;
    glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, &mx);
    Check("GL_MAX_3D_TEXTURE_SIZE at least 16", mx >= 16);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_3D, tex);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA, 4, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
    ErrCheck("glTexImage3D 4 x 4 x 4", GL_NO_ERROR);
    n = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_3D, &n);
    Check("GL_TEXTURE_BINDING_3D", (GLuint) n == tex);
    glEnable(GL_TEXTURE_3D);
    on = glIsEnabled(GL_TEXTURE_3D);
    Check("glIsEnabled(GL_TEXTURE_3D)", on == GL_TRUE);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    for (k = 0; k < 4; k++)
        Quad3(40.0f * (float) k, ((float) k + 0.5f) / 4.0f);
    glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 2, 4, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, yel);
    ErrCheck("glTexSubImage3D slice 2", GL_NO_ERROR);
    Quad3(200.0f, 2.5f / 4.0f);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    Quad3(240.0f, 0.25f);                       /* halfway between slice 0's centre and slice 1's */
    ErrCheck("drawing it", GL_NO_ERROR);
    glFinish();
    Px(16, 316, px);
    seen = px[0] | px[1] | px[2];
    if (!seen)
        PutStr("  (no pixels read back: the null card -- GL errors only)\n");
    else
    {
        for (k = 0; k < 4; k++)
        {
            Px(40 * k + 16, 316, px);
            Check(k == 0 ? "slice 0 at r 0.125: red" : k == 1 ? "slice 1 at r 0.375: green"
                  : k == 2 ? "slice 2 at r 0.625: blue" : "slice 3 at r 0.875: white",
                  px[0] > (col[k][0] ? 200 : -1) && px[0] < (col[k][0] ? 256 : 40)
                  && px[1] > (col[k][1] ? 200 : -1) && px[1] < (col[k][1] ? 256 : 40)
                  && px[2] > (col[k][2] ? 200 : -1) && px[2] < (col[k][2] ? 256 : 40));
        }
        Px(216, 316, px);
        Check("glTexSubImage3D: slice 2 yellow", px[0] > 200 && px[1] > 200 && px[2] < 40);
        Px(256, 316, px);
        Check("GL_LINEAR between slices 0 and 1: half red, half green",
              px[0] > 100 && px[0] < 156 && px[1] > 100 && px[1] < 156 && px[2] < 40);
    }
    glDisable(GL_TEXTURE_3D);
    glBindTexture(GL_TEXTURE_3D, 0);
    glDeleteTextures(1, &tex);
    mglSwitchDisplay();
}

/* M7: the raster position, glDrawPixels (with the zoom), glBitmap */
static void CaseM7(void)
{
    static GLubyte red[4 * 4 * 4], green[4 * 4 * 4];
    static const GLubyte bits[8] = { 0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55 };
    GLubyte px[4], bg[4];
    GLfloat rp[4];
    GLint valid;
    int i, seen;

    PutStr("GLV31 M7: raster position, glDrawPixels, glBitmap\n");
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (GLdouble) W, 0.0, (GLdouble) H, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_TEXTURE_2D);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glGetError();
    for (i = 0; i < 16; i++)
    {
        red[4 * i] = 255; red[4 * i + 1] = 0; red[4 * i + 2] = 0; red[4 * i + 3] = 255;
        green[4 * i] = 0; green[4 * i + 1] = 255; green[4 * i + 2] = 0; green[4 * i + 3] = 255;
    }
    glRasterPos4f(100.0f, 100.0f, 0.0f, 1.0f);
    glGetFloatv(GL_CURRENT_RASTER_POSITION, rp);
    glGetIntegerv(GL_CURRENT_RASTER_POSITION_VALID, &valid);
    Check("the raster position (100, 100), valid", valid && rp[0] > 99.5f && rp[0] < 100.5f
                                                    && rp[1] > 99.5f && rp[1] < 100.5f);
    glDrawPixels(4, 4, GL_RGBA, GL_UNSIGNED_BYTE, red);
    ErrCheck("glDrawPixels", GL_NO_ERROR);
    glRasterPos4f(200.0f, 100.0f, 0.0f, 1.0f);
    glPixelZoom(2.0f, 2.0f);
    glDrawPixels(4, 4, GL_RGBA, GL_UNSIGNED_BYTE, green);
    glPixelZoom(1.0f, 1.0f);
    ErrCheck("glDrawPixels with glPixelZoom 2", GL_NO_ERROR);
    glColor4f(0.0f, 0.0f, 1.0f, 1.0f);
    glRasterPos4f(300.0f, 100.0f, 0.0f, 1.0f);      /* the colour of the raster position: blue */
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glBitmap(8, 8, 0.0f, 0.0f, 10.0f, 0.0f, bits);
    ErrCheck("glBitmap", GL_NO_ERROR);
    glGetFloatv(GL_CURRENT_RASTER_POSITION, rp);
    Check("glBitmap moved the raster position by 10", rp[0] > 309.5f && rp[0] < 310.5f);
    glDepthFunc(GL_LESS);
    glFinish();
    Px(10, 10, bg);
    Px(101, 101, px);
    seen = px[0] | px[1] | px[2];
    if (!seen)
        PutStr("  (no pixels read back: the null card -- GL errors only)\n");
    else
    {
        Check("glDrawPixels: red at (101, 101)", px[0] > 200 && px[1] < 40 && px[2] < 40);
        Px(106, 106, px);
        Check("glDrawPixels: nothing past 4 x 4", Same(px, bg));
        Px(206, 106, px);
        Check("glPixelZoom 2: green at (206, 106)", px[1] > 200 && px[0] < 40);
        Px(209, 109, px);
        Check("glPixelZoom 2: nothing past 8 x 8", Same(px, bg));
        Px(300, 100, px);
        Check("glBitmap: bit set (0, 0) in the raster colour", px[2] > 200 && px[0] < 40);
        Px(301, 100, px);
        Check("glBitmap: bit clear (1, 0) leaves the background", Same(px, bg));
    }
    mglSwitchDisplay();
    /* outside the view: invalid, and glDrawPixels draws nothing */
    glRasterPos4f(-5000.0f, 0.0f, 0.0f, 1.0f);
    glGetIntegerv(GL_CURRENT_RASTER_POSITION_VALID, &valid);
    Check("a raster position outside the view: not valid", valid == 0);
    glDrawPixels(4, 4, GL_RGBA, GL_UNSIGNED_BYTE, red);
    ErrCheck("glDrawPixels at an invalid position: no error", GL_NO_ERROR);
    glDrawPixels(4, 4, GL_DEPTH_COMPONENT, GL_FLOAT, red);
    ErrCheck("glDrawPixels(GL_DEPTH_COMPONENT): GL_INVALID_OPERATION", GL_INVALID_OPERATION);
}

/* --- main ------------------------------------------------------------------- */

/* A vertex program's draw, the framebuffer object bound or unbound right
 * behind it, a draw again, no read and no finish in between: the whole state
 * goes out while the last draw may still run, SE_VAP_CNTL without the
 * program's bit first. Without SE_TCL_STATE_FLUSH ahead of it the same write
 * stopped the card behind a glClear (0.74, fixed in 0.75). 64 instructions
 * (long.vp) and 128 vertices a draw, so that it does still run; red comes out
 * at 58/128, which the program alone adds. The last case: a stopped card
 * takes nothing with it but this. */
#define BIND_ROUNDS 20              /* a cell each: 4 across, 5 up, 16 x 12 pixels */

static void Cell(int i, int blue)
{
    float x, y;
    int k;

    x = (float) (16 * (i % 4));
    y = (float) (12 * (i / 4));
    glColor3f(0.0f, blue ? 0.0f : 1.0f, blue ? 1.0f : 0.0f);
    glBegin(GL_QUADS);
    for (k = 0; k < 32; k++)
    {
        glVertex2f(x + (float) (k & 15), y + (float) (6 * (k >> 4)));
        glVertex2f(x + (float) (k & 15) + 1.0f, y + (float) (6 * (k >> 4)));
        glVertex2f(x + (float) (k & 15) + 1.0f, y + (float) (6 * (k >> 4)) + 6.0f);
        glVertex2f(x + (float) (k & 15), y + (float) (6 * (k >> 4)) + 6.0f);
    }
    glEnd();
}

/* how many of the cells are not theirs: odd ones blue, or (turn) the even ones */
static int CellsWrong(int turn)
{
    GLubyte px[4];
    int i, bad, blue;

    bad = 0;
    for (i = 0; i < BIND_ROUNDS; i++)
    {
        blue = (i + turn) & 1;
        Px(16 * (i % 4) + 8, 12 * (i / 4) + 4, px);
        if (px[0] < 100 || px[0] > 132 || (blue ? px[1] > 40 : px[1] < 200) || (blue ? px[2] < 200 : px[2] > 40))
            bad++;
    }
    return bad;
}

static void CaseBinds(void)
{
    static const GLubyte blank[64 * 64 * 4];
    GLuint tex, fb, vp;
    GLubyte px[4];
    int i, seen, win, obj;

    PutStr("GLV31: a program's draw, glBindFramebufferEXT, a draw, 20 rounds without a read\n");
    glGetError();
    R200ShadersBase = OpenLibrary((STRPTR) R200SHADERS_NAME, R200SHADERS_VERSION);
    if (R200ShadersBase == NULL)
    {
        PutStr("  (no r200shaders.library, or not this RadeonGL's: left out)\n");
        return;
    }
    vp = 0;
    r2sGenProgramsARB(1, &vp);
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, vp);
    r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, (LONG) sizeof(vp_long), vp_long);
    ErrCheck("a program of 64 instructions", GL_NO_ERROR);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, blank);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffersEXT(1, &fb);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, tex, 0);
    Check("RGBA8 alone: COMPLETE", glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    Px(8, 8, px);
    seen = px[0] | px[1] | px[2];
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(0, 0, 64, 64);           /* the same in both */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, 64.0, 0.0, 64.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    r2sEnable(GL_VERTEX_PROGRAM_ARB);
    for (i = 0; i < BIND_ROUNDS; i++)
    {
        Cell(i, i & 1);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
        Cell(i, !(i & 1));
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    }
    glFinish();
    win = CellsWrong(0);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
    obj = CellsWrong(1);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    r2sDisable(GL_VERTEX_PROGRAM_ARB);
    if (seen)
    {
        if (win != 0 || obj != 0)
            Printf("    (cells wrong: %ld in the window, %ld in the framebuffer, of %ld each)\n", (LONG) win, (LONG) obj,
                   (LONG) BIND_ROUNDS);
        Check("the window's cells, each behind a bind to 0", win == 0);
        Check("the framebuffer's cells, each behind its bind", obj == 0);
    }
    else
        PutStr("  (no pixels read back: the null card -- GL errors only)\n");
    glViewport(0, 0, W, H);
    glDeleteFramebuffersEXT(1, &fb);
    glDeleteTextures(1, &tex);
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, 0);
    r2sDeleteProgramsARB(1, &vp);
    CloseLibrary(R200ShadersBase);
    R200ShadersBase = NULL;
    ErrCheck("the end of the case", GL_NO_ERROR);
    mglSwitchDisplay();
}

int main(void)
{
    struct RDArgs *rda;
    LONG args[2];
    static GLubyte white[8 * 8 * 4];
    GLuint tex;
    int i;

    (void) ver;
    args[0] = args[1] = 0;
    rda = ReadArgs((STRPTR) "SWEEP/S,VERBOSE/S", args, NULL);
    if (rda == NULL)
    {
        PrintFault(IoErr(), (STRPTR) "GLV31");
        return 20;
    }
    verbose = args[1] != 0;
    if (!MiniGLOpen())
    {
        PutStr("GLV31: no minigl.library\n");
        FreeArgs(rda);
        return 20;
    }
    Printf("GLV31: %s", (LONG) MiniGLBase->lib_IdString);
    if (MiniGLBase->lib_Version < 31 || MiniGLDispatch->structSize < sizeof(MGLDispatchTable))
    {
        Printf("GLV31: minigl.library %ld.%ld with a table of %ld bytes (31 needs %ld): "
               "slots 206-275 not offered\n",
               (LONG) MiniGLBase->lib_Version, (LONG) MiniGLBase->lib_Revision,
               (LONG) MiniGLDispatch->structSize, (LONG) sizeof(MGLDispatchTable));
        MiniGLClose();
        FreeArgs(rda);
        return 5;
    }
    mglChoosePixelDepth(32);
    if (!mglCreateContext(0, 0, W, H))
    {
        PutStr("GLV31: no context\n");
        MiniGLClose();
        FreeArgs(rda);
        return 20;
    }
    mglEnableSync(GL_FALSE);
    Printf("GLV31: %s\n", (LONG) glGetString(GL_RENDERER));
    for (i = 0; i < 8 * 8 * 4; i++)
        white[i] = 255;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glGetError();

    if (args[0])
        Sweep(tex);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glGetError();
    CaseVBO();
    CaseM3();
    CaseM4();
    CaseM6();
    CaseM7();
    CaseM8();
    CaseM8Prog();
    CaseM9();
    CaseLists();
    CaseM10();
    CaseBinds();                        /* last: it may stop the card */

    Printf("GLV31: GL error 0x%04lx at the end; %ld failed\n", (LONG) glGetError(), (LONG) fails);
    glDeleteTextures(1, &tex);
    mglDeleteContext();
    MiniGLClose();
    FreeArgs(rda);
    return fails ? 10 : 0;
}
