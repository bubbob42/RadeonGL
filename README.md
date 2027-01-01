# RadeonGL

A `minigl.library` for the ATI Radeon R200 family (Radeon 8500, 9000, 9100,
9200, 9250) on Picasso96, for AmigaOS 3.x on a 68040 or 68060 -- or, in a
second build, on a 68020 or 68030 with a 68881 or 68882.

RadeonGL draws with the Radeon's own 3D engine. It needs no Warp3D: it
programs the card's command processor through Picasso96, one lock a frame,
while the Workbench keeps running. Since 0.70 it is a `minigl.library`
31.0: the 275 functions of the current MiniGL interface (dispatch ABI 5),
so programs built with the 31.0 SDK open it, and programs built with the
29.x SDK run on it as before.

## Contents

- [Download](#download)
- [Features](#features)
- [Contexts](#contexts): the four kinds, each frame, input, size, ending and
  restarting, several at once, watching from outside
- [Not implemented yet](#not-implemented-yet)
- [GLQuake benchmarks](#glquake-benchmarks)
- [Requirements](#requirements)
- [Building](#building)
- [Layout](#layout)
- [Licence](#licence)
- [Made with AI](#made-with-ai)
- [Credits](#credits)

## Download

The binary release is in [`release/`](release): `RadeonGL.lha`, the
package (Installer, manuals in English and German, card test, demos, the
licences and the source), and `RadeonGL.readme`, what it is and what it
needs.

## Features

- **Drawing:** every GL primitive (points, lines, line strips and loops,
  triangles, strips, fans, quads, quad strips, polygons), in immediate mode
  and from vertex arrays (`glDrawArrays`, `glDrawElements` with 8-, 16- and
  32-bit indices). `glDisable(MGL_ARRAY_TRANSFORMATIONS)` means the
  program's arrays are little-endian, as in MiniGL V30 (0.20; drawn vertex
  by vertex).
- **The fast path:** compiled vertex arrays (`glLockArraysEXT`) go to the
  card as indexed draws, `glDrawArrays` inside the lock too (since 0.22;
  before, vertex by vertex); an upload cache keeps what a program sends again
  unchanged in the card's memory. Since 0.18 it gives that memory to
  textures that find no room, half at a time down to 1 MB, then all of it.
  Since 0.70 a locked range bigger than the 512 KB the card's stream holds
  goes to the card in pieces; before, it was drawn vertex by vertex (a
  14,586-vertex model under a vertex program: 3.2 -> 19.2 fps).
  Since 0.77 `glDrawArrays` and `glDrawElements` without a lock take one of
  their own where it pays (2000 vertices: 23.8 -> 8.5 ms).
- **Static arrays (`GL_RGL_static_arrays`, RadeonGL's own extension):** a
  program whose arrays never change says so with
  `glHint(GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST)` (`0x52474C01`); the upload
  cache then knows them by address instead of reading their bytes every
  frame. `GL_DONT_CARE` switches it off again, `GL_FASTEST` forgets every
  such array (before the program frees or refills one). It covers arrays
  of positions plus two texture units without a colour array (GLQuake's
  world), GLQuake's models, and every lit layout (with normals). `glHint(GL_RGL_STATIC_INDICES_HINT, GL_NICEST)` (`0x52474C02`)
  does the same for 16-bit index lists: keyed by address, count and lock,
  never read again -- for lists built once (GLQuake draws whole chunks of
  its world from them, and lets the card cull what is hidden). Both share
  `GL_FASTEST`'s forgetting. Other `minigl.library`s do not name the
  extension: test the extension string first.
- **Transformation and rasterising on the Radeon:** the full float matrix
  stack (`glFrustum`, `glOrtho`, `glRotatef`, `glTranslatef`, `glScalef`,
  push, pop, load, multiply), viewport, depth range.
- **Textures:** six units (multitexture: `GL_ARB_multitexture`, also
  under MiniGL's name `GL_MGL_ARB_multitexture`), RGB565, ARGB4444,
  ARGB1555, ARGB8888 (for `GL_RGB8` and `GL_RGBA8`), I8 and AI88 in
  the card's memory (16 MB, up to 32 MB with `RadeonGLHeapMax`), nearest and linear filters, mipmaps
  bilinear and trilinear (`GL_LINEAR_MIPMAP_LINEAR`, the R200's own
  blend between two levels; up to 0.17 `GL_LINEAR_MIPMAP_NEAREST` and
  `GL_NEAREST_MIPMAP_LINEAR` were drawn the wrong way round), anisotropic
  filtering, repeat, clamp, border
  clamp and mirrored repeat, the
  environments MODULATE, REPLACE, DECAL, BLEND and ADD
  (`GL_EXT_texture_env_add`), `glTexSubImage2D` updates.
- **GL 1.3's texturing (since 0.17),** as values to the calls MiniGL 29.1
  has: units 2 to 5, cube maps (`GL_TEXTURE_CUBE_MAP`, with `glTexGen`'s
  `GL_REFLECTION_MAP` and `GL_NORMAL_MAP`), the full combiner (`GL_COMBINE`:
  `GL_ARB_texture_env_combine`, dot3, crossbar and ATI's combine3), border
  clamp, mirrored repeat, anisotropy, LOD control and bias, a separate
  specular colour, `GL_RESCALE_NORMAL`, `GL_BGRA` and the packed pixel
  types. The extension string names each. Since 0.24 such draws inside
  `glLockArraysEXT` go the fast way too (GLBench's Motherboard 20.1 -> 31.8
  fps). GLQuake's path is compiled as
  before: within half a percent of 0.16. 32-bit
  textures also take `GL_BGRA` with `GL_UNSIGNED_INT_8_8_8_8_REV`: native
  0xAARRGGBB words, the card's own texel, copied as they are (a 422 x 102
  texture in 22 ms on a Mediator, the bus speed).
- **Lighting on the Radeon's TCL:** `glLight`, `glMaterial`,
  `glLightModel` (ambient, local viewer, two-sided), `glColorMaterial`,
  `GL_NORMALIZE`; eight lights, directional, local and spot, with
  attenuation; normals from `glNormal` and `glNormalPointer`. Lit compiled
  vertex arrays take the fast path too, with their normals in the stream.
- **Texture coordinates from the TCL:** `glTexGen` with `GL_OBJECT_LINEAR`,
  `GL_EYE_LINEAR` and `GL_SPHERE_MAP` (S and T, per unit), and texture
  matrices (`glMatrixMode(GL_TEXTURE)`).
- **Fog and lines:** `glFog` (linear, exp, exp2; computed by the TCL from
  the eye depth), `glLineWidth` up to 64 pixels.
- **Reading back:** `glReadPixels` (RGBA, RGB, red, green, blue, alpha,
  luminance; every GL 1.1 type; the whole pack state of `glPixelStorei`)
  and MiniGL's `mglWriteShotPPM`,
  through Picasso96 from the card's memory (about 4 MB a second on a
  Mediator).
- **The rest of MiniGL 29.1's calls:** GLU (`gluPerspective`,
  `gluLookAt`, `gluBuild2DMipmaps`, spheres, cylinders and disks,
  `gluErrorString`), `glArrayElement`, `glInterleavedArrays`,
  `glMultiDrawArrays`, the double-precision matrix calls, the texture
  environments `GL_BLEND` (with `glTexEnvfv`'s colour) and RGBA `GL_DECAL`,
  texture uploads in every GL 1.1 layout and type (`glPixelStorei`) and
  `glReadPixels` in every type, the `glGet` queries 29.1 answers, and
  MiniGL's own main loop with its key, mouse and idle callbacks.
- **MiniGL 31.0's calls (since 0.70):**
  - vertex buffer objects (`glGenBuffers` ... `glMapBuffer`): arrays and
    element lists kept in fast RAM; an element-buffer draw locks the
    vertices it uses by itself, so it goes the fast way. Since 0.80 buffers
    filled with `GL_STATIC_DRAW` are drawn from the card's memory, as under
    the static hints: 9750 coloured triangles a draw 0.61 -> 23.5 million a
    second, lit 0.24 -> 8.9 (not yet: one texture unit without lighting and
    without a float colour array, 8- and 32-bit indices, units above 1);
  - framebuffer objects (`GL_EXT_framebuffer_object`): drawing into a
    texture (RGBA8, RGB565, RGB5_A1, RGBA4) with a 16-bit depth
    renderbuffer, and `glGenerateMipmapEXT`, each level drawn by the card
    from the one above; `glReadPixels` and the copies into textures read a
    bound framebuffer object;
  - stencil: 8 bits beside a 24-bit depth buffer, made at a program's
    first stencil call (a program that never calls it keeps its 16-bit
    depth buffer);
  - compressed textures (S3TC: DXT1, DXT3, DXT5) stored as they come, 3D
    textures (level 0), six user clip planes, all 16 logic operations, the
    32 x 32 polygon stipple;
  - the pixel path: `glRasterPos4f`, `glDrawPixels`, `glBitmap` (a glyph
    cache keeps GLUT text's characters on the card) and `glPixelZoom`;
  - the accumulation buffer (`glAccum`), 16 bits a channel in fast RAM;
  - vertex blending (`GL_ARB_vertex_blend`, up to four matrices) through
    the R200's TCL, and the matrix palette (`GL_ARB_matrix_palette`, 64
    matrices) blended on the CPU, both in display lists and with
    `glPolygonMode` `GL_LINE` and `GL_POINT` too (since 0.73);
  - texture parameters as floats and vectors and their queries (the border
    colour too), `glDrawRangeElements`, `glColorSubTable` and the colour
    table queries; palettes of a texture's own and the shared palette
    (`GL_EXT_paletted_texture`'s rules), looked up again when they change.

  Programs that use none of them run almost as fast as with 0.61 (GLQuake's
  demo1 0.3 % slower, GLBench's Car Showroom 1.5 %): the new calls live
  behind the old ones and switch in at their first use.
- **Fragments:** blending, alpha test, depth test with every function,
  depth mask, polygon offset and `mglSetZOffset`, back-face culling,
  scissor, colour mask, flat and smooth shading, point size, antialiased
  lines (`GL_LINE_SMOOTH`, since 0.24); polygons drawn
  as lines or points (`glPolygonMode`); point sprites
  (`GL_ARB_point_sprite`, since 0.77): a texture over every point, up to
  2047 pixels, and a size of its own for each from a vertex program.
- **MiniGL 29.1 contexts:** a Picasso96 screen of its own, 16 or 32 bit, up
  to 2048 x 2048, with MiniGL's lock modes; every mode of the card
  (`mglGetSupportedScreenModes`), a context in a chosen mode, the size
  switched while the program runs (`mglResizeContext`), vertical sync
  without tearing (`mglEnableSync`: the copy goes down the screen ahead of
  the beam).
- **Two or three buffers:** two copied onto the screen, or three
  (`mglChooseNumberOfBuffers(3)` or `RadeonGLBuffers=3`) shown by panning a
  screen three times as tall or by Intuition's `ChangeScreenBuffer`
  (`RadeonGLFlip=csb`; `csbnowait` skips the wait for each switch's
  DispMessage: not safe on Picasso96, for tests only); a program may
  switch while it runs (GLQuake's Video Options > Display sync). The card
  shows a new third only from the next vertical blank on, so since 0.15
  the Radeon waits for that blank before it draws into the third just
  left (0.14 tore); since 0.16 the program's own task pans, at the start
  of the next frame, and the Radeon waits only until a refresh has passed
  since the pan. Panning is the fastest way without tearing: GLQuake's
  demo1 at 1280 x 720 runs at 32.4 fps (0.15: 31.3; the copy with
  vertical sync 29.9, without it 32.2), at 1920 x 1080 at 30.6 (0.15:
  27.9; 22.4, 28.7). Since 0.17 a program with short frames learns the
  screen's line time from its own waits as well: Zod Engine waited on the
  beam for hundreds of frames at its start before (68 to 702 waits a
  minute), now twice.
- **Supersampling (since 0.25):** `SetEnv RadeonGLSupersample 2x2` draws a
  program on a screen of its own at twice the width and twice the height,
  and the Radeon filters each frame down onto the screen, every pixel the
  mean of four: edges no longer step, and textures show their finer
  detail. `1x2` doubles the height only (half the work; it smooths floors,
  ceilings and the horizon) and is what 1280 x 720 gets, as the Radeon
  draws at most 2048 pixels wide. Read when the screen opens; a program may
  set it for itself as a local variable. The Radeon does the extra work,
  not the 68060: GLQuake's demo1 at 640 x 480 runs at 33.4 fps with it and
  33.7 without (at 1280 x 720 with 1x2: 32.2 against 34.1). With three
  buffers the frame is filtered into a hidden one, which is then shown by
  panning or, with `RadeonGLFlip=csb`, by `ChangeScreenBuffer`; with two it
  is copied onto the screen. Off, with a line in the log, when the
  card has no room for the bigger picture. Since 0.26 a program can ask what
  its screen got: `glGetString(GL_RGL_SUPERSAMPLE)` (`0x52474C07`,
  RadeonGL's extension `GL_RGL_supersample`) answers `2x2`, `1x2`, `off`, or
  `off: ` and the reason (beyond 2048 pixels, no room on the card).
  `GL_RGL_supersample_flip` among the extensions says that this library pans
  with supersampling, `GL_RGL_supersample_csb` that it switches with
  `ChangeScreenBuffer`: a program that asked for two buffers because of it may
  ask for three. GLQuake for R200 68k 1.8 offers it under Video Options >
  Supersampling (Off, 2x, 4x) and shows what the screen got. GLQuake,
  without (left) and with 2x2 (right), and below a part of each, four times
  enlarged:

  ![GLQuake e1m1 at 640 x 480 without and with supersampling](images/supersampling-e1m1-640.png)

  ![GLQuake's start map at 640 x 480 without and with supersampling](images/supersampling-start-640.png)

  And 1280 x 720 with 1x2, a part twice enlarged (only the steps of
  nearly horizontal edges go):

  ![GLQuake e1m1 at 1280 x 720 without and with 1x2 supersampling](images/supersampling-e1m1-720.png)
- **Windows and bitmaps:** a context in the program's window
  (`mglCreateContextFromWindow`), in a window of its own on the default
  public screen (`mglChooseWindowMode`), or drawing straight into the
  program's board bitmap (`mglCreateContextFromBitMap`, the program shows
  it and can draw into it too), on any 15-, 16- or 32-bit screen of the
  Radeon; resizable with `mglResizeContext`.
- **Several programs at once:** each its own context (a screen, a window or
  a bitmap) and its own dispatch table; they take turns on the Radeon flush
  by flush. While more than one draws, each waits for its frame and sends
  its whole state again; one program alone runs exactly as before.
- **"Is anything drawing?":** a public port named `RadeonGL`
  (`lib/rglport.h`) tells other programs how many contexts draw on the
  Radeon, how many of them are games on a screen of their own, and when the
  last command list went to the card. Read it under `Forbid()` and copy
  what you need before `Permit()`; no port means RadeonGL is not loaded.
  A program that shares the card can stay off it while a game runs.
  Version 2 (0.28) adds the programs on the card with their memory and
  texture heap, and the textures that did not fit, with the program.
  `RglPort` (`src/probe/rglport.c`) shows it.
- **A game has the card while its screen is in front (0.28):** a context
  on a screen of its own counts as a game. While its screen is in front,
  other programs' new window and bitmap contexts are refused (`NULL`, and
  "busy" in their log), and the ones they have are held: a window keeps its
  last picture, a bitmap's frames and reads report `GL_INVALID_OPERATION`
  so its program can draw without the card (Herald does). With the
  Workbench in front its GL programs draw, and games behind another screen
  draw nothing and run on. The program's own further contexts are never
  refused. No program needs to change; the game's log counts what was
  refused and held.
- **Running out of video memory is told (0.28):** when textures did not
  fit, a requester at the program's end says how many, who holds the
  card's memory, and what helps: a bigger `RadeonGLHeapMax` when the card
  still has room, otherwise closing other programs on the Radeon
  (`RadeonGLVramRequester=0` turns it off). The log has the count and the
  frame of the first, RadeonStat shows it under Did not fit.
- **Shaders (0.60):** `r200shaders.library`, a second library beside
  `minigl.library`, gives programs the R200's two programmable stages under
  the calls of the extensions the chip was made for: vertex programs
  (`ARB_vertex_program`: up to 128 instructions and 192 parameters since
  0.77, 64 and 96 before, 12
  temporaries and, since 0.74, an address register, so that one draw can
  hold many parts that move by themselves; compiled on the host by
  `tools/vpcompile.py` and checked again by the library) and fragment shaders (`ATI_fragment_shader`: two
  passes of up to 8 instructions, 6 texture reads a pass, 2D textures and
  cube maps). A program opens it after its MiniGL context; on any other
  `minigl.library` the open fails and the program draws without. Programs
  that do not open it run as fast as with 0.28 (GLQuake A/B, 12 pairs:
  27.80 s both). Lit models drawn from locked arrays should say
  `GL_RGL_STATIC_ARRAYS_HINT` when their arrays never change: only then do
  their vertices stay in the card's memory (a cel-shaded scene: 8 -> 56
  fps). The calls, an example and the limits:
  [`lib/r2s/README.md`](lib/r2s/README.md); example programs in
  [`shaders/vp/`](shaders/vp).
- **Safety:** every command list is checked before the Radeon runs it
  (`RadeonGLCheck=0` turns it off for speed). A hung 3D engine is reset,
  in stages and by a watchdog in the vertical blank even when another
  program is stuck waiting for the card, so it no longer freezes the
  machine (`RadeonGLWatchdog`). A frame counts as hung only when the
  Radeon has read no new commands for half a second (since 0.21; up to
  0.20 any frame busy for longer was reset and dropped). Since 0.19 RadeonGL also avoids the R200
  hang itself: the chip stalls when the texture setup changes while
  blended pixels are still in flight, so it waits for the engine at
  exactly those moments (DevilutionX: 51 hangs in 2149 frames before,
  none in 3503 now). Since 0.61 alpha-tested pixels count too: a texture
  unit switched on right after alpha-tested drawing hung the chip as well
  (DevilutionX's dungeon seams build: one or two hangs a run on 0.60,
  none now), and everywhere else the library waits no more often than
  0.60 did.
- **The package:** an Installer, manuals in English and German, a card test,
  a card report for bug reports and four demos (`demos/`), and Trio, which
  runs three of them at once, each a program of its own in a window of its
  own on the Workbench, placed by `mglCreateContext`'s coordinates.
- **GLBench**, the benchmark that grew up beside RadeonGL (its feature
  tests found several of the bugs fixed above), now lives in its own
  repository together with its online score list.
- **RadeonStat:** what the card is doing, in a window on the Workbench
  (from its icon) or a line a second (from a Shell): how busy the engine,
  the 3D pipeline, the 2D engine and the command processor are, the
  command queue, the card memory Picasso96 has handed out, the programs on
  the card and what the rest of the system holds, textures that did not
  fit, the front screen's measured refresh and pixel clock, and a busy
  history graph. Read-only; its settings are the icon's Tool Types
  (`src/probe/rstat*.c`), `PUBSCREEN` opens its window on another public
  screen, and on a small one (640 x 256 in Topaz 8) the window is built
  compactly so that all of it fits.
- **The preferences editor (0.28):** `SYS:Prefs/RadeonGL` sets RadeonGL's
  environment variables on four pages, each explained where the pointer
  rests: Use, Save (with AmigaOS 3.2's ENV: link to ENVARC:), presets, a
  list of test switches left set, English and German (`src/prefs/`).
  `RadeonGL FROM <preset> USE` applies a preset from a script.

## Contexts

How a program gets a context, draws with it, and ends it. This is MiniGL
29.1's interface (31.0 keeps it); RadeonGL's own additions are named as
such.

### The four kinds

| Call | What the program gets |
|---|---|
| `mglCreateContext(x, y, w, h)` | a Picasso96 screen of its own on the Radeon, in the mode that fits w x h best (16 bit if there is one, else 32) |
| `mglCreateContextFromID(id, &w, &h)` | the same in exactly that mode (`mglGetSupportedScreenModes` lists them; `w` and `h` come back as its size); `MGL_SM_BESTMODE` acts as `mglCreateContext`, `MGL_SM_WINDOWMODE` gives a window as in the next line |
| `mglChooseWindowMode(GL_TRUE)`, then `mglCreateContext(x, y, w, h)` | a window of its own on the default public screen, at x, y |
| `mglCreateContextFromWindow(window)` | drawing in the program's window: each frame is drawn on the card and copied into the inner area at `mglSwitchDisplay`; the window stays the program's |
| `mglCreateContextFromBitMap(bitmap)` | drawing straight into the program's bitmap on the Radeon; the program shows it, and may draw into it too |

A window or bitmap must be on a screen of the Radeon board in 15, 16 or
32 bits (R5G5B5PC, R5G6B5PC, B8G8R8A8). Anything else -- another board,
8 or 24 bits -- gets NULL and no requester; the log file says why. The
largest context is 2048 x 2048.

Before the create a program may call `mglChoosePixelDepth` (16 or 32 bit
for a screen), `mglChooseNumberOfBuffers` (2, or 3: shown by panning or
`ChangeScreenBuffer`, see [Features](#features)) and `mglChooseWindowMode`.
The window choice belongs to the program that made it: it is forgotten
when a context is deleted.

### Each frame

Draw, then `mglSwitchDisplay(context)`: one flush sends the frame to the
card and shows it -- copied or switched on a screen, copied into a window,
left in place in a bitmap. `mglEnableSync(context, GL_TRUE)` holds the
copy until the beam has passed (no tearing). `mglLockDisplay` is accepted
and does nothing. `mglLockBack` (0.20) hands out the frame being drawn:
everything drawn so far is finished first, then its address, pitch and
Warp3D's pixel format (`W3D_FMT_R5G6B5PC`, `_R5G5B5PC` or `_B8G8R8A8`, the
R200's little-endian layouts), until `mglUnlockDisplay`, the next
`mglSwitchDisplay`, a resize or the context's end. Reading it crosses the
bus slowly.

### Input

`mglGetWindowHandle(context)` (and `mglGetInputWindowHandle`) is the window
to take input from: the screen context's own window, or the window the
context draws in. A resize replaces it, and `mglDeleteContext` closes it.

### Changing the size

`mglResizeContext(context, w, h)` opens a new screen (or back buffer) at
the new size; textures and static arrays survive. Ask for the window again
afterwards. `GL_FALSE` means the size stayed: `glGetString(GL_RGL_RESIZE_ERROR)`
(`0x52474C05`, RadeonGL's extension `GL_RGL_resize_error`) says why, for
example "not enough memory for the back buffer". The same size asked for
again reopens the screen when the program changed its buffering (two or
three buffers, `RadeonGLFlip`) or `RadeonGLSupersample`, or when the screen
is supersampled (its back buffer is bigger than the size asked for). Up to
0.77 `RadeonGLSupersample` alone did not count on a screen that was not
supersampled yet: a program that is to run with these too changes its
buffering for that reopen.

### Ending, and starting again

`mglDeleteContext(context)` frees the context with its screen or window
and its textures. Any task of the program may delete it, also one that
did not create it (a render subtask, an exit handler; since 0.27 -- before,
only the creating task could, and the delete was refused without a word).
A context its task never deleted goes at that task's last `CloseLibrary`,
and whatever is left when the last program closes the library goes then:
a context made by a task that never opened the library itself (it used
the main task's table) no longer stays until a reboot.

A program may delete its context and create a new one while
`minigl.library` stays open, to restart with new settings. Its textures
must then be uploaded again, and the old window is gone: a loop that holds
the window across `GetMsg` while a key callback restarts the context ends
up on a freed message port. Leave the input loop when the context changed.

### Several at once

Each program gets its own context and dispatch table; they take turns on
the Radeon flush by flush (see [Features](#features)). Since 0.28 a game
(a context on a screen of its own) has the card while its screen is in
front: other programs' contexts are refused or held then (see "A game has
the card" in [Features](#features)). Calls without a
context argument use the calling task's newest context. Texture memory:
up to 16 MB for a screen context, 8 MB for a window or bitmap context
unless `RadeonGLHeapMax` (2 to 32) says otherwise; above 16 MB only when the board has room, the size steps down until it fits.

### Watching from outside

The public port `RadeonGL` (`lib/rglport.h`, under "Is anything drawing?"
in [Features](#features)) counts the contexts that draw on the Radeon and
how many of them are games on a screen of their own; the counts change
when a context is created or deleted, not at each frame.

## Not implemented yet

RadeonGL answers all 275 functions of `minigl.library` 31.0 (a few
accepted without effect). Not there yet:

- Reading the depth buffer; line stipple (not in MiniGL's interface).
- Framebuffer objects draw into a 2D texture level only: no colour
  renderbuffers, depth textures, 24-bit or stencil renderbuffers, 1D, 3D
  or cube-map targets. 3D textures have level 0 only. Vertex blending and
  the matrix palette are slow (5,000 to 38,000 vertices a second): no
  Amiga program needs them yet.
- Generic 32-bit textures (`GL_RGBA`, 4) are stored with 16 bits -- ask
  for `GL_RGBA8` or `GL_RGB8` to keep 8 bits.
- Contexts on a 24-bit or 8-bit screen (the Radeon draws 15, 16 and 32
  bit). Textures beyond the heap are not swapped out.
- Accepted without effect: edge flags and colour-index values,
  `GL_POINT_SMOOTH` and `GL_POLYGON_SMOOTH`,
  `glDrawBuffer` and `glReadBuffer`, texture priorities.
- A 3D texture's coordinates are divided by q at each corner, all others at
  each pixel (`glTexCoord4f`, `glTexCoordPointer` with four, a texture
  matrix's q row, `glTexGen` for Q; since 0.80).
- Paletted textures: since 0.70 a texture can have its own palette
  (`glColorTable(GL_TEXTURE_2D)` while it is bound), and the shared one
  serves while `GL_SHARED_TEXTURE_PALETTE_EXT` is on; when either changes,
  the textures showing it change too. A texture with neither keeps the
  colours of its upload, as in MiniGL 29.1 (one palette a context, applied
  when a `GL_COLOR_INDEX` image is uploaded). A `GL_RGBA` palette is read
  as A, R, G, B (MiniGL's order).
- Texture edges as in every MiniGL: `GL_CLAMP` holds the last texels, the
  same as `GL_CLAMP_TO_EDGE` (Warp3D, which the classic MiniGL draws
  through, has no border mode). GL 1.1 would blend a filtered texture with
  the border colour at its edge; `GL_CLAMP_TO_BORDER` (since 0.17) does.
- Display lists keep the calls themselves (textures, matrices, materials,
  states, nested lists; 29.1 keeps only glBegin/glEnd vertices). Not kept,
  as in 29.1: `glTexImage2D`/`glTexSubImage2D` and vertex array draws run
  at once. Since 0.23 a list's plain geometry (glBegin/glEnd triangles to
  polygons, filled GLU quadrics) is gathered at `glEndList` into arrays in
  the card's memory and drawn in one go (GLBench's Juggler 6.5 -> 15.6 fps).
- GLUT as in 29.1: one window a program or a game-mode screen, the
  callbacks, `glutGet`, the five solid shapes; resizing calls reshape,
  the close gadget ends `glutMainLoop`.

## GLQuake benchmarks

[GLQuake Turbo](https://github.com/bubbob42/GLQuakeTurbo) (up to 1.11:
GLQuake for R200 68k), the RadeonGL edition of GLQuake for `minigl.library`
(a separate project and archive): its timedemos (all frames, no sound) on
the test machine, an A4000D with a 68060 at 50 MHz on a CyberStorm MK II,
Mediator, Radeon 9200, AmigaOS 3.2, Picasso96 3.6. GLQuake 1.9 and RadeonGL
0.28 (the release builds), the command check off (`RadeonGLCheck=0`, as
GLQuake's start window sets it), two buffers, vertical sync off; 2 December
2026 after a fresh boot, each the mean of three runs at different load
addresses. Frames a second:

| Demo | 320 x 240 | 640 x 480 | 1280 x 720 |
|---|---:|---:|---:|
| demo1 | 34.8 | 33.8 | 34.2 |
| demo2 | 29.8 | | 29.1 |
| demo3 | 29.3 | | 28.0 |

On 30 November (GLQuake 1.7.1, RadeonGL 0.25, not after a fresh boot) the
same table read demo1 32.1 / 31.5 / 31.7, demo2 29.3 / 28.6, demo3
28.0 / 26.8. Most of demo1's gain is GLQuake 1.9's face cull (by Dimitris
"midwan" Panokostas): world faces wholly off the view's sides are no longer
drawn, which took 7.3% off demo1's time in an interleaved A/B on one day.
The rest of the difference is the day: the machine itself varies by a few
per cent from one session to the next (below).

Both programs of this table were built with GCC 6.5 corrected for two
code-generation faults (a floating-point compare left out after a register
move, two stores merged wrongly). Built with the old and with the corrected
compiler, they ran demo1 at 320 x 240 in exactly the same time, 27.92
seconds, averaged over six load addresses taken in turn.

On 30 November RadeonGL 0.24 and 0.25 ran alternating at each load
address: every figure within half a per cent (on average 0.1%), so
supersampling costs nothing while it is off.

**Supersampling** (`RadeonGLSupersample`, since 0.25): demo1 drawn at
twice the size and filtered down; GLQuake 1.9 and RadeonGL 0.28 on
2 December 2026, off and on alternating at three load addresses, each the
mean of three runs. Where the 68060 sets the pace, the Radeon's extra work
is nearly free; at 1280 x 720 it draws 1.8 million pixels a frame, and its
share shows:

| Screen | Off | Supersampling | Drawn at |
|---|---:|---:|---|
| 640 x 480 | 33.7 | 33.4 (2x2) | 1280 x 960 |
| 1280 x 720 | 34.1 | 32.2 (1x2) | 1280 x 1440 |

On 30 November (GLQuake 1.7.1, RadeonGL 0.25) supersampling cost 0.3% at
640 x 480 and 4.1% at 1280 x 720 (31.5 / 31.4 and 31.7 / 30.4): the faster
the game, the more the card's share counts.

**1920 x 1080** (11 November 2026): GLQuake 1.3 and RadeonGL 0.11, each
figure one run at one load address, not the mean of three, and not after a
fresh boot. Picasso96's 1920 x 1080 modes ran at 50 Hz with reduced
blanking (115 MHz pixel clock). Frames a second:

| Demo | 16 bit | 32 bit |
|---|---:|---:|
| demo1 | 28.6 | 21.8 |
| demo2 | 25.7 | |
| demo3 | 23.6 | |

GLQuake's `-bpp 15` opens the same 16-bit screen (R5G6B5) on the Radeon. The
32-bit figure is a single run earlier that evening in the same mode. The test
machine's monitor (DVI) blacked out briefly several times during the 16-bit
runs, but not during the 32-bit one, at the same pixel clock; the series was
stopped there. That machine's 5 V supply sags under heavy load (under
investigation), so these blackouts are not taken as RadeonGL's.

GLQuake 1.3 brings back the textures under water: 1.2 drew those surfaces
from misread vertices (a compiler fault). demo2 in 1.3: 29.8 fps at
320 x 240 and 28.3 at 1280 x 720, against 1.2's 29.5 and 24.6 in the same
series on RadeonGL 0.11 -- 15% faster at 1280 x 720. GLQuake 1.2 on
RadeonGL 0.8 (7 November): demo1 33.5 / 32.5 / 32.9, demo2 30.6 / 26.0,
demo3 28.9 / 27.5.

Where code lands in memory matters as much as what it does. GLQuake runs
about 1.5% slower on 0.11 than on 0.8 (demo1 at 320 x 240, interleaved:
29.53 against 29.03 seconds), yet profiles show the same work in the
library and an unchanged routine taking twice the time at another
address: the library grew from 118 to 191 KB, its hot code moved, and on
the 68060's 8 KB caches GLQuake's and the library's hot code collide more.
A change that only moved data cost 0.8% by itself. The machine also
varies by a few per cent from one session to the next, so a single run,
or figures from different days, decide nothing.

- The same timedemos with the Aminet source (built for the 68060) on
  RadeonGL 0.6: demo1 24.4 / 23.7 / 23.3, demo2 21.7 / - / 17.9,
  demo3 21.4 / - / 19.9 -- the edition 1.2 and 0.8 are 35 to 45% faster.
  The Aminet binary itself is a 68020 build and slower still on a 68060.
- Vertical sync (on in GLQuake by default) makes a frame wait for the
  beam: about 2% in play at 800 x 600.
- **With the command check on** (RadeonGL as installed) every command
  list is checked first: in 0.4 that took demo1 at 320 x 240 from 24.4
  to 19.1 fps.
- **The 68020/68030 build** (0.4, on the same 68060 for comparison):
  demo1 17.1 with the check on, 22.8 with it off. A real 68030 is far
  slower than that.

The 68060 sets the pace, not the Radeon: sixteen times the pixels cost
about one frame a second.

A tester's A4000D (BFG9060, 68060 at 75 MHz, Prometheus Firestorm,
RadeonGL 0.6, check off, 8-bit lightmaps, demo1 without sound): 43.0 fps at
320 x 240, 41.5 at 640 x 480; direct 43.7 and 42.2. Its bridge writes to the
card as fast as the Mediator (8.6 MB/s); its memory is 2.4 times as fast as
the CyberStorm MK II's, its clock 1.5 times.

## Requirements

- A Radeon 8500, 9000, 9100, 9200 or 9250, driven by Picasso96 3.6 or
  newer with its Radeon driver (`Radeon.card`).
- A 68040 or 68060 with FPU (built for the 68060), or a 68020 or 68030 with
  a 68881 or 68882 (the second build, `dist/Libs/RadeonGL030`). The
  Installer picks the right one; a build refuses to open on a CPU it cannot
  run on.
- AmigaOS 3.1 or newer (tested on 3.2).
- A PCI bridge for the card: tested with the Mediator and, by a tester,
  the Prometheus Firestorm.

## Building

The toolchain is the AmigaOS cross-development starter this project grew
from: `m68k-amigaos-gcc` (libnix) for the library, SAS/C 6.58 through
`vamos` for the C89 check of the core, FS-UAE for unattended tests, a host
`cc` and Python 3 for the tests and tools.

Not in this repository (or the release archive's Source drawer), to be
fetched from Aminet:

- **The Picasso96 developer files** (`P96_SDK=`, default
  `~/Developer/AmigaSDK/Picasso96Develop`): the library and the probes.
- **Thomas Richter's openpci kit** (`driver/other/openpci68k.lha`), for the
  probes only: its `Include` tree goes to `sdk/openpci/include`, and
  `fd2pragma --infile openpci.fd --clib include/clib/openpci_protos.h
  --special 40` makes the GCC inline header. Its licence lets it travel only
  as Thomas Richter's whole archive.

| Command | What |
|---|---|
| `gmake rgl-lib` | `dist/Libs/RadeonGL/minigl.library` |
| `gmake demos` | `dist/Demos/`: Spinner, Glow, Landscape, Showcase, Trio |
| `gmake glsmoke probes` | GLSmoke (the card test), R200Info, RadeonStat and the other probes |
| `gmake test` | the host tests (the core, the packet layer, the R200 simulator) |
| `gmake autotest T=<name>` | one FS-UAE test from `test/auto` (the head of each test says what it checks) |
| `gmake release-stage release-archive release-aminet release-drawer` | the release package: `dist/RadeonGL.lha`, the Aminet pair (copied to `release/`), `DEV:Release` |

GLQuake, the program RadeonGL is measured with, is not part of this
repository: its RadeonGL edition, **GLQuake Turbo**, lives in
[bubbob42/GLQuakeTurbo](https://github.com/bubbob42/GLQuakeTurbo)
(source, Installer, the binary releases; up to 1.11 they are called GLQuake
for R200 68k, `GLQuakeR200.lha`). It uses RadeonGL's
static-arrays extension and is the fastest way to play Quake on RadeonGL.
To play the Aminet GLQuake on RadeonGL, or to run its benchmarks, see
[`glquake-bench/`](glquake-bench): start scripts with sound and LAN, where
to get GLQuake, how to install it. For development, GLQuake's source lives
beside this repository (`GLQUAKE_DIR`, default
`../RadeonGL-GLQuake`); `gmake glquake glquake-data` builds it and copies
the game data (never committed).

## Layout

| Path | What |
|---|---|
| `lib/` | the library: the MiniGL shell, the hooks, the card back end, the null card |
| `lib/r2s/` | `r200shaders.library`: vertex programs and fragment shaders (0.60) |
| `shaders/vp/` | example vertex programs for `tools/vpcompile.py` |
| `src/core/` | the GL core: state, matrices, vertices, arrays, textures |
| `src/r200/` | the R200 layer: packets, emitter, ring, command processor, checker |
| `src/probe/` | the hardware probes (R200Info, BusBench, ...) |
| `demos/` | the demonstrators |
| `glquake-bench/` | start scripts for GLQuake on RadeonGL, and how to install it |
| `install/` | the Installer script and the drawer's scripts |
| `guide/` | the manuals (English, German) and the Aminet readme |
| `test/` | host tests and FS-UAE tests |
| `tools/` | build, packaging and analysis tools |
| `sdk/` | the MiniGL 29.1 SDK, the 31.0 SDK made from it (`tools/make_sdk31.py`: the library builds against it), the R200 microcode and other headers |

## Licence

`minigl.library` contains MiniGL (the library shell and the 29.1
programming interface) and is therefore under the Hyperion MiniGL Open
Source License: it may only be used on AmigaOS, and the source code of
every change has to be published. RadeonGL's own code is also available
under the MIT licence. The R200 microcode is AMD's (MIT); the register
definitions follow the MIT-licensed Linux radeon, Mesa r200 and
xf86-video-ati drivers. Everything is in [LICENSE](LICENSE).

## Made with AI

RadeonGL was made with the help of AI. Claude, an AI model by Anthropic,
wrote most of its code, its tests and its documentation, working under the
direction of Marcus Gerards, who made the design decisions. Every release
was tested on real hardware.

## Credits

- **Thomas Richter:** Picasso96 3 and its Radeon driver, `openpci.library`,
  and his advice on using Picasso96 with the Radeon; his `68060.library`
  and `mmu.library` ran on the test machine, his LhA builds the package.
- **Alexander Kneer and Tobias Abt:** Picasso96.
- **Hyperion Entertainment (Hans-Jörg and Thomas Frieden):** MiniGL.
- **Steffen "MagicSN" Häuser:** `minigl.library` 29.1, its shell, its
  dispatch interface and its SDK.
- **Frank Wille, Steffen Häuser and Dennis Boon:** GLQuake for
  `minigl.library`, after id Software's Quake.
- **Advanced Micro Devices:** the R200 microcode.
- **Martin "Mason" Merz:** the preferences editor's icon and the RadeonGL
  drawer's, drawn for RadeonGL; the Install, AmigaGuide and text icons,
  AmigaOS 3.2's own, used with his permission.
- **ATI Technologies, VA Linux Systems, Precision Insight, The Weather
  Channel and Tungsten Graphics, Red Hat**, and the authors of the Linux
  radeon and Mesa r200 drivers (among them Dave Airlie, Alex Deucher,
  Jerome Glisse, Kevin E. Martin, Gareth Hughes and Keith Whitwell), whose
  code is the public record of the R200.
- **The tools:** amiga-gcc (Stefan "Bebbo" Franke), amitools and vamos
  (Christian Vogelgsang), FS-UAE (Frode Solheim), libnix, SAS/C, and the
  AmigaOS 3.2 NDK (Hyperion).
