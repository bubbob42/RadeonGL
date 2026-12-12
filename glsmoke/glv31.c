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
 * rc 0 PASS, 5 not offered (a library older than 31), 10 FAIL, 20 no setup.
 */
#include <exec/types.h>
#include <exec/libraries.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/minigl.h>

static const char ver[] = "$VER: GLV31 0.3 (12.12.2026)";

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

/* --- main ------------------------------------------------------------------- */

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

    Printf("GLV31: GL error 0x%04lx at the end; %ld failed\n", (LONG) glGetError(), (LONG) fails);
    glDeleteTextures(1, &tex);
    mglDeleteContext();
    MiniGLClose();
    FreeArgs(rda);
    return fails ? 10 : 0;
}
