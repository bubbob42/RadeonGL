/*
 * rglglut.h -- a task's GLUT state (rglglut.c), for the queries rglss.c
 * answers itself (2026-12-27).
 */

#ifndef RADEONGL_RGLGLUT_H
#define RADEONGL_RGLGLUT_H

#include <exec/types.h>
#include <libraries/minigl_dispatch.h>

struct Glut
{
    struct Glut *next;
    struct Task *task;
    void (*display)(void);
    void (*idle)(void);
    void (*key)(unsigned char key, int x, int y);
    void (*reshape)(int width, int height);
    LONG init_x, init_y, init_w, init_h;
    ULONG mode;
    LONG gm_w, gm_h, gm_bpp, gm_hz;
    GLcontext ctx;              /* glutCreateWindow's or glutEnterGameMode's */
    ULONG game;                 /* ctx is game mode's screen */
    ULONG posted;               /* glutPostRedisplay */
    ULONG first;                /* reshape and draw before the first idle */
    ULONG w, h;                 /* the size reshape last heard */
    LONG mouse_x, mouse_y;      /* the pointer, top-left origin */
    ULONG t0_s, t0_us;          /* glutInit's time */
    GLUquadricObj *quad;        /* the shapes' quadric */
    char title[80];
};

struct Glut *Rglg_Me(void);     /* the calling task's; NULL without memory */
int RglHook_GLUTGet(GLenum state);
int RglHook_GLUTGameModeGet(GLenum query);

#endif
