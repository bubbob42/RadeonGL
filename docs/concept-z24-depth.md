# Deeper depth: Z24 when a program asks for it (scheduled item 2, 2026-11-25)

The user, 2026-11-25 01:20: "Schedule 1-4 for tomorrow". Item 2 as
scheduled: "Z24 + 8-bit stencil (the R200 has no 32F) when a program asks
for more than 16 bits (mglChooseZBufferDepth > 16) ... opt-in only (twice
the depth traffic). It is the door to stencil."

**This branch holds the concept only.** Every piece of it changes how the
card lays out and tests depth, which only the card can confirm, and the
A4000D was down all night. Implementation waits for the user's word and a
running Hamiller.

## Findings that change the scope

1. **MiniGL 29.1 has no stencil calls.** Its dispatch table and headers
   carry no glStencilFunc, glStencilOp, glStencilMask or glClearStencil
   (only GLUT_STENCIL and GL_STENCIL_TEST as names). A MiniGL program
   cannot use a stencil buffer, so the stencil half of Z24S8 is out of
   reach. **What the item buys is depth precision: 24 bits instead of
   16** (less z-fighting in big scenes, a nearer near plane). Stencil
   would need new dispatch slots, a V30-side agreement, and is a separate
   item.
2. **The cost is not on the bus.** The depth buffer lives and stays in
   video RAM. Twice the depth bytes is traffic between the R200 and its own
   memory, not over the Mediator, and the 68060 sets GLQuake's pace (README
   "Speed"). So Z24's speed cost may be small. It must be measured, not
   assumed (GLQuake A/B with the switch forced on).

## What changes (code sites, 0.19)

| Where | Now | With Z24 |
|---|---|---|
| lib/rglcompat.c `Hook_mglChooseZBufferDepth` | ignored | bits > 16 asks for Z24 at the next context (as MiniGL: before MGLCreateContext); `RadeonGLDepth 24` (env) as the user's override |
| lib/card.c `AllocTarget` | depth pitch (w + 63) & ~63, rows in bands of 16, 2 bytes | Z32-class tiles are 32 x 16 pixels (memory r200-z16-depth-tiles), so the 64-pixel pitch still holds; **4 bytes** a pixel: size doubles |
| src/core/hwvalid.h ZSTENCILCNTL | R_DEPTH_FORMAT_16BIT_INT_Z (0) | the 24-bit format (Mesa r200_reg.h: 24BIT_INT_Z, Z24 + 8 bits stencil in one dword; to check against the header before use); stencil test ALWAYS, stencil writes off |
| src/core/frame.c the clear | 16-bit format in the clear's ZSTENCILCNTL | the same format (a clear in the wrong format writes half the depth) |
| src/r200/r2emit.c defaults | 16-bit | the context's format |
| src/core/hwvalid.h glPolygonOffset | units / 65535 | units / 16777215 (GL: units are steps of the buffer) |
| src/core/compat.c GL_DEPTH_BITS | 16 | 24 |
| src/r200/r2check.c | knows the depth formats' bytes | check it accepts the 24-bit one and its size |
| lib/rgl.c, card.c target info | depth_pitch | plus the format |

Window z itself needs no rescaling: the core hands the R200 z in [0, 1]
(r2emit.c R2E_Viewport: z scale (zf - zn) / 2, offset (zf + zn) / 2, no
65535 in it), and the format decides the bits (Mesa r200UpdateWindow
scales by DepthMax and back by 1/DepthMax: the same numbers for 16 and 24
bits). The depth-precision picture on the card confirms it.

## The layout problem

Three of the sites are on GLQuake's measured path: ValidateOnce (the
hottest code), frame.c (inside the core) and card.c (CardFlush.part moves
with any growth of the file). A context variable OR'ed into ZSTENCILCNTL
costs a load and an OR in ValidateOnce_N, and every byte there or in
frame.o moves the hot code behind it (0.19's lesson: about 1% for 1.5 KB,
and the layout lottery on top).

Candidate shape (to be measured, not decided here):

- **Z24 contexts take ValidateOnce_W**, the GL 1.3 copy already selected
  by `tex_x | comb_x | wide_on`: a fourth routing flag, and only the W copy
  ORs the depth format. ValidateOnce_N stays 0.18's code. (If W sits in
  front of hot code in hwstate.o, its growth moves that code. Check the map
  first. If so, W moves to a late object and a pad keeps the core in place,
  the RGL_DISPATCH_PAD way.)
- The clear's format from a variable in frame.c (cold code, but inside the
  core: check the map).
- card.c's depth size: a byte count from a variable. Best after the 0.20
  candidate "watchdog into a late file", which gives card.c its 0.18 shape
  back. Then measure this change alone.

## Tests (when built)

- Host: the packets for a Z24 context (ZSTENCILCNTL format in both
  validate paths and the clear; the polygon-offset constant), the target
  size; GL_DEPTH_BITS 24; 16-bit contexts byte-identical to now.
- Card: a depth-precision picture (two nearly coplanar quads far away:
  z-fighting at 16 bits, clean at 24), the user's eye; GLQuake A/B with
  Z24 forced (the cost); GLMix death screen + Pelt (the hang fix must hold
  with the bigger buffer).

## Open questions (for the user)

1. Depth precision only, stencil left for a later item (no MiniGL API for
   it): agreed?
2. Is there a program that asks for 24 bits today (Quake 2/3 ports,
   Heretic II?), to test with and to justify the layout work?
3. Order: the 0.20 card.c cleanup (watchdog into a late file) first, then
   this?
