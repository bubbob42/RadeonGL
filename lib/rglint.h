/*
 * rglint.h -- the library's context (rgl.c), shared with the hooks linked
 * after the hot code (rgllight.c, rglread.c). The core is its first
 * member: Rgl_Core()'s pointer is the context's.
 */

#ifndef RADEONGL_RGLINT_H
#define RADEONGL_RGLINT_H

#include "core.h"
#include "card.h"
#include "r2ring.h"
#include "nullcard.h"
#include "rgl_dispatch.h"

struct RglDL;                   /* rgldlist.c */
struct RglVbo;                  /* rglvbo.h */

struct Rgl
{
    struct Core core;           /* first: a context's pointer is its core's */
    struct Rgl *next;           /* the list of contexts (W3) */
    ULONG real;                 /* the Radeon (rad), else the null card */
    struct Card rad;
    struct R2Ring ring;
    struct NullCard card;
    ULONG *ring_mem;
    ULONG *heap_mem;
    ULONG heap_size;
    struct Window *win;         /* the null card's window */
    ULONG win_app;              /* ... is the program's (FromWindow): not ours to close */
    ULONG kind;                 /* CARD_KIND_* asked for */
    struct Task *owner;
    ULONG frame;
    ULONG frame_dw_max;
    ULONG last_dwords;
    ULONG unimpl[(DISPATCH_SLOTS + 31) / 32];
    char log[160];
    ULONG no_lock;              /* RadeonGLLocked=0: locked arrays the immediate way */
    const char *err_where;      /* the hook that raised the first GL error */
    ULONG err_arg;              /* its enum argument */
    ULONG dump_frame;           /* 0: no dump */
    ULONG dump_written;         /* dwords of packets written, 0 = none */
    char dump_path[160];
    UWORD *ptr_blank;           /* MGLSetPointer: an empty sprite (chip RAM) on the input window */
    ULONG resizes;              /* mglResizeContext calls that changed the size (2026-11-06) */
    ULONG resize_failed;        /* ... that kept the old one */
    char resize_why[96];        /* the last one's reason */
    /* MiniGL's main loop (rglcompat.c, 2026-11-08): the program's handlers */
    IdleFn ml_idle;
    KeyHandlerFn ml_key;
    MouseHandlerFn ml_mouse;
    SpecialHandlerFn ml_special;
    ULONG ml_running;
    ULONG ml_close;             /* the close gadget ends the loop (GLUT, rglglut.c) */
    struct RglDL *dl;           /* display lists (rgldlist.c), made at the first list call */
    /* the task table's state hooks (rgltable.c, 2026-11-12); at the end,
     * so that nothing above moves */
    ULONG tab_armed;            /* the core reports this context's vnorm and pm_mask */
    ULONG tab_hooks;            /* the groups the task's table holds (TAB_LIT, TAB_PM) */
    MGLDispatchTable *tab_table;    /* ... that table */
    /* mglLockBack (rglread.c, 2026-11-25): the program's lock of the back
     * buffer, held in rad.b[lb_index].lock; 0 = none */
    LONG lb_lock;
    ULONG lb_index;
    /* a game has the card (rglread.c, 2026-12-02): counted in the game's
     * context, the refusals of other programs' contexts; in another
     * program's context, its frames and reads held back meanwhile */
    ULONG prio_refused;
    char prio_last[32];         /* ... the last refused program */
    ULONG prio_held;
    ULONG prio_reads;
    ULONG prio_game;            /* a game: a screen of its own on the Radeon (the null card's
                                 * too with RadeonGLPrioNull=1, for tests); the port counts these */
    /* video memory (2026-12-02, docs/concept-vram-2026-12.md; rglread.c) */
    char prio_name[24];         /* the program, for the port's list and the requester */
    ULONG vram_seen;            /* core.heap.fails already looked at */
    ULONG vram_shr;             /* ... the upload cache's shrinks (stat_uc_shrinks) */
    ULONG vram_ucr;             /* ... its refused grows (stat_uc_refused) */
    ULONG vram_tex;             /* textures that did not fit (not the retries) */
    ULONG vram_first;           /* the frame of the first refusal + 1, 0 none */
    /* big locked draws in pieces (2026-12-04, docs/concept-locked-split-2026-12.md;
     * rglsplit.c, rgltable.c's SPLIT slots, src/core/arraysplit.c); at the end */
    struct CoreSplit split;
    ULONG split_lock;           /* a lock past split_min is held: the SPLIT slots */
    ULONG split_min;            /* Core_SplitMin, 0 = not worked out yet */
    /* minigl 31 M4 (rgl31.c): the Z24S8 buffer's KB from the first stencil
     * call on (0: Z16 all along), for the log; at the end */
    ULONG z24_kb;
    /* 2026-12-24 (rgl31.c Rgl_HeapLoss, texlost.c): the program's textures
     * that went with a texture heap, and those it loaded again; at the end */
    ULONG tex_lost, tex_back;
    struct RglVbo *vbo;         /* 2026-12-29: its vertex buffer objects (rglvbo.h); at the end */
};

/* rgl.c: every context, newest first (W3) */
extern struct Rgl *rgl_list;

/* rglport.c (linked behind the hot code): the public port "RadeonGL" */
void Port_Add(void);
void Port_Remove(void);
/* the empty sprite MGLSetPointer shows, one for all contexts, never freed (rgl31.c) */
UWORD *Rgl_BlankImage(void);
void Port_Count(void);
void Port_Live(struct Rgl *r);     /* 2026-12-02: its heap use in the snapshot */
void Port_Refused(struct Rgl *r, ULONG n);  /* n more texture allocations refused */
ULONG Port_List(char *out, ULONG len, ULONG *other);  /* "GLQuake 27.0 MB, ..."; the board's rest */
void Rgl_VramLine(struct Rgl *r);  /* rgllog.c: the first refusal, at once */

/* rgllog.c (linked behind the hot code): the delete log and a refusal */
void Rgl_WriteLog(struct Rgl *r);
void Rgl_ViewsAttach(struct Rgl *r);    /* cardview.c: R4, the back end's bitmap views */
void Rgl_Refused(struct Rgl *r, const char *why);
void Rgl_RefusedBusy(const char *path, const char *task);   /* 2026-12-02: a game had the card */
/* rgl.c's dispatched creators, the hooks in front of them in rglread.c
 * (2026-12-02: a game on a screen of its own has the card) */
void *RglMake_Context(int offx, int offy, int w, int h);
void *RglMake_FromWindow(struct Window *window);
void *RglMake_FromBitMap(struct BitMap *bitmap);
void *RglMake_FromID(GLint ID, GLint *w, GLint *h);
void RglMake_ChooseWindowMode(GLboolean flag);
void Prio_Reset(void);         /* the window wish is gone with its program's context */
/* A context that could not be made after the card opened (2026-11-14,
 * Reflector's 8 MB report of 2026-11-08: a NULL without a word): why, in
 * the log only; step RGL_NOCTX_*, err a GL error or 0. The words live in
 * rgllog.c, behind the hot code: rgl.o sits in front of the layout pad */
#define RGL_NOCTX_NULLMEM  1    /* the null card's ring and heap */
#define RGL_NOCTX_CORE     2    /* Core_Init */
#define RGL_NOCTX_WINDOW   3    /* the null card's window */
void Rgl_NoContext(struct Rgl *r, ULONG step, ULONG err);
extern ULONG Rgl_UnimplEarly[];         /* rgl.c: slots called before any context */
/* rglcompat.c (linked last): glGet with the context's buffering known */
extern const char Rglc_Extensions[];    /* GL_EXTENSIONS (rglcompat.c) */
/* shell.c: the calling task's own dispatch table, NULL on the shared one */
MGLDispatchTable *Shell_TaskTable(void);
/* rgl.c: the bodies of four hooks whose Hook_ entries are rglread.c's
 * (they give mglLockBack's lock back first; rgl.o keeps its size) */
void Rgl_DeleteContext(GLcontext context);
void Rgl_SwitchDisplay(GLcontext context);              /* rglss.c, then: */
void Rgl_SwitchDisplayBase(GLcontext context);          /* rgl.c */
void Rgl_UnlockDisplay(GLcontext context);
GLboolean Rgl_ResizeContext(GLcontext context, GLsizei width, GLsizei height);     /* rglss.c, round */
GLboolean Rgl_ResizeContextBase(GLcontext context, GLsizei width, GLsizei height);
/* rgldlist.c: a context's lists freed; glGet's list names; a list being
 * made (its recorders hold the task table's slots) */
void Rgldl_Free(struct Rgl *r);
BOOL Rgldl_Recording(struct Rgl *r);
BOOL Rgldl_RecU(GLcontext x, APTR fn, ULONG u);
BOOL Rgldl_RecFv(GLcontext x, APTR fn, ULONG e, const GLfloat *v, ULONG n);
/* rgl31.c: the function a list's call fn runs as now */
APTR V31_Replay(GLcontext x, APTR fn);
/* rglcoord4.c: glTexCoord2f and glMultiTexCoord2f with r (and q) set back.
 * V31_TexR: cube maps or 3D textures came on (core31.c's core31_tex_r);
 * Coord4_Slots: a q did (coord4.c's core_coord4_slots) */
#define TAB_R   128UL       /* rgltable.c's group; c->q_slots: r to 0 ... */
#define TAB_Q   256UL       /* ... that alone: and q to 1 */
void  V31_TexR(struct Core *c);
ULONG Coord4_Slots(struct Core *c);
void  V31_AimRQ(MGLDispatchTable *t, ULONG want);
extern APTR rgl_list_tc2f, rgl_list_mtc2f;
/* rglglut.c: a task's GLUT state, when the task leaves */
void Rglg_ClientGone(struct Task *task);
/* rglcompat.c: the GLU quadric object (opaque to programs); its settings first */
struct GLUquadricObj_t
{
    struct CoreQuadric q;
    MGLUfuncptr error;          /* GLU_ERROR's callback, or NULL */
};
struct Core *Rglc_TaskCore(void);       /* the calling task's newest context */
BOOL Rgldl_Get(struct Rgl *r, ULONG pname, LONG *out);
void Rglc_GetFloatv(struct Core *c, ULONG pname, float *out);
void RglHook_MGLSetState(GLcontext context, GLenum cap, GLboolean state);  /* rgl.c, from rglsmooth.c */
/* rgl.c's glLockArrays hook up to 0.60, kept for its bytes: rglsplit.c's
 * Hook_GLLockArrays does its work and the split's one compare */
void RglHook_GLLockArrays(GLcontext context, GLuint first, GLsizei count);
/* rglss.c: the window target's pixels a pixel of the program's, 1 or 2 each
 * (core31.c's core31_units) */
void Ss_Window(struct Core *c, ULONG *rx, ULONG *ry);
/* ... and the target's drawn into now: 1 and 1 in a framebuffer object */
void Ss_Units(GLcontext context, ULONG *rx, ULONG *ry);
UBYTE *Ss_CopyRect(struct Rgl *r, LONG x, LONG y, LONG w, LONG h);
void RglHook_MGLWriteShotPPM(GLcontext context, char *filename);                                /* rglread.c */
/* supersampling (rglss.c) wraps these, 2026-11-30 */
void RglHook_GLViewport(GLcontext context, GLint x, GLint y, GLsizei width, GLsizei height);   /* rgl.c */
void RglHook_GLScissor(GLcontext context, GLint x, GLint y, GLsizei width, GLsizei height);    /* rgl.c */
void RglHook_GLPointSize(GLcontext context, GLfloat size);                                     /* rgl.c */
void RglHook_GLLineWidth(GLcontext context, GLfloat width);                                    /* rgllight.c */
void RglHook_GLGetDoublev(GLcontext context, GLenum pname, GLdouble *params);                  /* rglcompat.c */
void RglHook_GLReadPixels(GLcontext context, GLint x, GLint y, GLsizei width, GLsizei height,
                          GLenum format, GLenum type, GLvoid *pixels);                         /* rglread.c */
void Rglc_GetFloatvBase(struct Core *c, ULONG pname, float *out);                              /* rglcompat.c */
void Rglc_GetIntegervBase(struct Core *c, ULONG pname, LONG *out);                             /* rglcompat.c */
void Rgl_ViewsAttachBase(struct Rgl *r);                                                       /* cardview.c */
const GLubyte *RglHook_GLGetString(GLcontext context, GLenum name);                           /* rgl.c */
void RglHook_GLFinish(GLcontext context);                                                      /* rgl.c */
/* 2026-12-12, v31: rgl31.c holds the glGet slots now (the 31 names first);
 * these are what they were, renamed alone, so their objects keep their bytes */
void RglHook_GLGetFloatv(GLcontext context, GLenum pname, GLfloat *params);                    /* rgl.c */
void RglHook_GLGetIntegerv(GLcontext context, GLenum pname, GLint *params);                    /* rgl.c */
void RglHook_GLGetBooleanv(GLcontext context, GLenum pname, GLboolean *params);                /* rgl.c */
void SsHook_GLGetDoublev(GLcontext context, GLenum pname, GLdouble *params);                   /* rglss.c */
const GLubyte *SsHook_GLGetString(GLcontext context, GLenum name);                             /* rglss.c */
/* v31 M2 (rgl31.c, VBOs): the context's end, renamed alone */
void RglHook_GLColorTable(GLcontext context, GLenum target, GLenum internalformat, GLint width,
                          GLenum format, GLenum type, GLvoid *data);                       /* rglcompat.c */
void RglHook_MGLDeleteContext(GLcontext context);                                                                /* rglread.c */
/* 2026-12-24, a lost texture heap (texlost.c): renamed alone, rgl31.c's hooks go around them */
void RglHook_GLTexImage2D(GLcontext context, GLenum target, GLint level, GLint internalformat, GLsizei width,
                          GLsizei height, GLint border, GLenum format, GLenum type,
                          const GLvoid *pixels);                                          /* rgl.c */
GLint RglHook_GLUBuild2DMipmaps(GLcontext context, GLenum target, GLint internalFormat, GLsizei width,
                                GLsizei height, GLenum format, GLenum type, const GLvoid *data); /* rglcompat.c */
GLboolean RglHook_GLAreTexturesResident(GLcontext context, GLsizei n, const GLuint *textures,
                                        GLboolean *residences);                           /* rglcompat.c */
/* v31: the sub-images, renamed alone; rgl31.c's hooks call them, then drop the texel cache */
void RglHook_GLTexSubImage2D(GLcontext context, GLenum target, GLint level, GLint xoffset, GLint yoffset,
                             GLsizei width, GLsizei height, GLenum format, GLenum type,
                             const GLvoid *pixels);                                        /* rgl.c */
void RglHook_GLCopyTexSubImage2D(GLcontext context, GLenum target, GLint level, GLint xoffset,
                                 GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height); /* rglread.c */
/* v31: the reads, renamed alone; rgl31.c's hooks read a bound framebuffer object themselves */
void SsHook_GLReadPixels(GLcontext context, GLint x, GLint y, GLsizei width, GLsizei height,
                         GLenum format, GLenum type, GLvoid *pixels);                     /* rglss.c */
/* v31 M9: glMatrixMode, renamed alone; rgl31.c's takes M9's modes first */
void RglHook_GLMatrixMode(GLcontext context, GLenum mode);                                       /* rgl.c */
void V31_Aim(MGLDispatchTable *t, ULONG want);  /* rgltable.c's Aim, at its end: M9's blend slots */
void RglHook_GLCopyTexImage2D(GLcontext context, GLenum target, GLint level, GLenum internalformat,
                              GLint x, GLint y, GLsizei width, GLsizei height, GLint border); /* rglread.c */
/* rgl31.c's answers to rgltable.c (an element array buffer bound, the draw through it) */
ULONG V31_Want(struct Rgl *r);       /* rgltable.c's TAB_EBO (16) and TAB_X31 (32) for r */
void V31_Prep(struct Rgl *r, ULONG mode);   /* TAB_X31: validate, then core31.c's and sprite.c's registers */
void V31_Post(struct Rgl *r);        /* TAB_X31: after the draw, M4's Z16 registers back */
/* rgl.c's glDrawElements, renamed alone (2026-12-27): rgl31.c's hook goes in
 * front until the task's first glLockArraysEXT (V31_FirstLock) */
void RglHook_GLDrawElements(GLcontext context, GLenum mode, GLsizei count, GLenum type, const GLvoid *indices);
ULONG V31_FirstLock(struct Core *c);
ULONG V31_ProgCap(struct Rgl *r, ULONG cap, ULONG on);     /* r2sEnable of a cap rglprog.c does not know */
void V31_Ebo_GLDrawElements(GLcontext context, GLenum mode, GLsizei count, GLenum type, const GLvoid *indices);
void Rgltab_DrawElementsNoEbo(GLcontext context, GLenum mode, GLsizei count, GLenum type, const GLvoid *indices);
void Rglc_GetIntegerv(struct Core *c, ULONG pname, LONG *out);

#endif /* RADEONGL_RGLINT_H */
