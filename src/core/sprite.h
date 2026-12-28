/*
 * sprite.h -- point sprites and a vertex program's point size (sprite.c)
 */
#ifndef CORE_SPRITE_H
#define CORE_SPRITE_H

#include "core.h"

/* Per context, inside core31.c's record: a context that never turned
 * anything of this on has none (Core31_Sprite) */
struct CoreSprite
{
    ULONG on;                       /* GL_POINT_SPRITE_ARB */
    ULONG replace;                  /* bit u: GL_COORD_REPLACE_ARB of texture unit u */
    ULONG vpsize;                   /* GL_VERTEX_PROGRAM_POINT_SIZE_ARB */
    ULONG twice;                    /* the back buffer is 2 x 2 the screen (lib/rgl31.c) */
    ULONG sent;                     /* SE_TCL_POINT_SPRITE_CNTL as last written */
    ULONG flat;                     /* RE_CNTL is out without PERSPECTIVE_ENABLE */
};

struct CoreSprite *Core31_Sprite(struct Core *c, ULONG make);   /* core31.c: NULL, none yet */

/* glEnable / glIsEnabled: 1 when the cap is one of ours */
ULONG Sprite_Enable(struct Core *c, ULONG cap, ULONG on);
ULONG Sprite_IsEnabled(struct Core *c, ULONG cap, ULONG *on);

/* SE_TCL_POINT_SPRITE_CNTL, from the fog's part of the state block: the
 * register's only writer, but for fogfinal.c's PS_BASE while sprite_used is 0:
 * no context has had anything of this on */
#define PS_BASE (R_PS_SE_SEL_STATE | R_PS_MULT_CONST)
extern ULONG sprite_used;
void  Sprite_Emit(struct Core *c);

/* Around a draw, while Sprite_Active: Sync before anything of it goes out,
 * Points once core31.c's registers are out, Post after it */
ULONG Sprite_Active(struct Core *c);
void  Sprite_Sync(struct Core *c);
void  Sprite_Points(struct Core *c, ULONG mode);      /* these two: texproj.c, */
void  Sprite_Post(struct Core *c);
void  Sprite_PointsBase(struct Core *c, ULONG mode);  /* with sprite.c's part */
void  Sprite_PostBase(struct Core *c);

/* the library's: a context starts to need Sync, Points and Post */
extern void (*sprite_tell)(struct Core *c);

#ifdef RGL_SPRITE_PROBE
/* a build for the card's first look, never the shipped one (lib/rgl31.c
 * reads them): the PS_MULT bits under a program's size, 1: perspective
 * stays on for sprites, 1: no wait around RE_CNTL */
extern ULONG Sprite_ProbeMult;
extern ULONG Sprite_ProbePersp;
extern ULONG Sprite_ProbeNoWait;
#endif

#endif /* CORE_SPRITE_H */
