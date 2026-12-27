/*
 * rgltable.h -- hooks the task's table points at while a state needs them
 * (rgltable.c, linked last): lit vertices, polygons not filled.
 */

#ifndef RADEONGL_RGLTABLE_H
#define RADEONGL_RGLTABLE_H

#include "rglint.h"

/* The context's first lighting call (rgllight.c): from now on its task's
 * table follows its state (once per context; cheap afterwards) */
void Rgltab_Arm(struct Core *c);
/* glPolygonMode (rgl.c's hook): arms, then the core's call */
void Rgltab_PolygonMode(struct Core *c, ULONG face, ULONG mode);
/* rgldlist.c changed the task's slots (a list begun or ended): set them
 * again from the context's state */
void Rgltab_TableReset(struct Rgl *r);
/* The context goes (rgldlist.c Rgldl_Free): the library's hooks back */
void Rgltab_Free(struct Rgl *r);
/* glBegin/glEnd with polygon mode honoured: the PM slots, and what a
 * display list records and replays (rgldlist.c) */
void Rgltab_GLBegin(GLcontext context, GLenum mode);
void Rgltab_GLEnd(GLcontext context);
/* glClear with a running shader's quiet around it (vprog.c VProg_Quiet):
 * the VP slot, and what a display list records (rgldlist.c) */
void Rgltab_GLClear(GLcontext context, GLbitfield mask);
/* mglSwitchDisplay likewise: the VP slot, and glutSwapBuffers (rglglut.c) */
void Rgltab_SwitchDisplay(GLcontext context);
/* A lock past split_min (rglsplit.c's glLockArrays hook): split_min worked
 * out at the first lock; a real big lock arms the SPLIT slots (glDrawElements,
 * glDrawArrays, glUnlockArrays) until its unlock */
void Rgltab_SplitLock(struct Rgl *r, ULONG count);

#endif /* RADEONGL_RGLTABLE_H */
