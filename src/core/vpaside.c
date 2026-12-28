/*
 * vpaside.c -- vertex program and fragment shader aside for a draw of the
 * library's own (2026-12-27)
 *
 * glDrawPixels, glBitmap, glAccum's return and glGenerateMipmapEXT draw a
 * textured rectangle (rgl31.c PxQuad), and it is the fixed function's
 * whatever the program has on: the pixels are the picture. Up to 0.76 the
 * two stayed on. The rectangle came in the shader's colours and wherever the
 * vertex program put window coordinates. Its own matrices were written while
 * the program's bit was on, which can stop the CP (vprog.c HoldFixed,
 * MEASURED 2026-12-03), and over the program's code, which is the same
 * memory (vpfinal.c): the program's next draws ran a spoilt program when it
 * has more than 8 instructions, with fog or lighting on any program.
 *
 * Aside is glDisable's way for both, back is glEnable's: off flushes the
 * TCL's state behind the program's last draw, takes the shader's first pass
 * back and has the fixed function send all of its own again; on sends
 * nothing, the next draw sends program and shader again. VProg_Quiet is not
 * enough here: it is for a clear and a present, which bring every register
 * they need, and leaves the core taking a draw for the program's. With
 * neither enabled nothing goes out.
 *
 * Linked behind everything (Makefile CORE_V31), so that no code moves.
 */

#include "core.h"
#include "coreint.h"

/* outside glBegin; the answer is for VProg_AsideEnd. Both come through
 * texproj.c, which takes a generated Q aside as well (2026-12-28) */
ULONG VProg_AsideBase(struct Core *c)
{
    struct CoreVPState *s;
    ULONG was;

    s = c->vp;
    if (s == NULL)
        return 0;
    was = (s->enabled ? 1UL : 0UL) | (s->fs_enabled ? 2UL : 0UL);
    if (was & 1)
        VProg_Enable(c, 0);
    if (was & 2)
        VProg_FsEnable(c, 0);
    return was;
}

void VProg_AsideEndBase(struct Core *c, ULONG was)
{
    if (was & 1)
        VProg_Enable(c, 1);
    if (was & 2)
        VProg_FsEnable(c, 1);
}
