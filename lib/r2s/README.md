# r200shaders.library

Vertex programs and fragment shaders on the ATI R200 (Radeon 8500, 9000,
9100, 9200) for MiniGL programs, through RadeonGL. Its calls are those of
the two OpenGL extensions this hardware was made for:

- **ARB_vertex_program**: the programmable vertex stream replaces the
  fixed-function transform and lighting.
- **ATI_fragment_shader**: up to two passes of up to 8 instructions, 6
  texture reads a pass, and dependent reads in the second pass.

The library is a separate front, with vectors of its own. MiniGL's
dispatch table stays as it is. On any system that is not RadeonGL
(PiStorm3D's MiniGL, Warp3D's MiniGL), `OpenLibrary()` fails, and the
program draws without shaders.

**Status:** released with RadeonGL 0.60 (4 December 2026). The Installer
puts the library into `LIBS:` beside `minigl.library`.

## Using it

Open the library after the MiniGL context exists, from the task that
draws:

```c
#include <proto/r200shaders.h>
#include <r200shaders.h>

struct Library *R200ShadersBase;

R200ShadersBase = OpenLibrary(R200SHADERS_NAME, R200SHADERS_VERSION);
if (R200ShadersBase == NULL)
{
    /* not RadeonGL, or another RadeonGL release: draw without */
}
```

The calls act on the calling task's current context, like GL calls.
Errors go to `glGetError()`. For a refused program,
`r2sGetProgramErrorStringARB()` says why.

As the two extensions say:
- Every call except `r2sGetProgramErrorStringARB()` raises
  `GL_INVALID_OPERATION` between `glBegin` and `glEnd`, and does nothing.
- While `GL_VERTEX_PROGRAM_ARB` is enabled without a successfully loaded
  program bound, or `GL_FRAGMENT_SHADER_ATI` without a defined shader,
  every draw raises `GL_INVALID_OPERATION` and draws nothing. Disable it
  to draw with the fixed function.
- A refused `r2sProgramStringARB()` leaves the program object as it was.

### Vertex programs

In v1 the programs are compiled on the host. The text travels inside the
compiled blob, so another implementation could translate it.

```sh
python3 tools/vpcompile.py prog.vp -o prog.rvp           # a blob
python3 tools/vpcompile.py prog.vp -o prog.h --c-array PROG   # a C array
python3 tools/vpcompile.py prog.vp -o prog.rvp --disasm   # with a listing
```

```c
ULONG prog;

r2sGenProgramsARB(1, &prog);
r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog);
r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL,
                    sizeof(PROG), PROG);
r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 0, values);
r2sEnable(GL_VERTEX_PROGRAM_ARB);
/* draw as usual: glBegin/glEnd, glDrawArrays, glDrawElements, display
 * lists, gluSphere and friends; bind another program between draws */
r2sDisable(GL_VERTEX_PROGRAM_ARB);
```

v1 limits:
- 64 instructions, 96 parameters and 12 temporaries. Each parameter
  source after the first in one instruction costs a copy, so in practice
  the instructions run out first. A large program has more of both (below).
- Inputs are what MiniGL's vertices carry: `vertex.position` (xyz),
  `vertex.normal`, `vertex.color` (primary), and `vertex.texcoord[n].xy`
  of texture units that are enabled. A unit without an enabled texture
  has no coordinates in the vertices: passing them on to its own
  `result.texcoord[n]` is harmless (nothing reads them), but a draw while
  the program carries them into the position, a colour, fog, the point
  size or an enabled unit's coordinates raises `GL_INVALID_OPERATION`.
- One address register (since RadeonGL 0.74): `ADDRESS a; ARL a.x, t.x;`,
  then `array[a.x + n]` with n -64..63, on a `PARAM` array. So one draw can
  hold many rigid parts, each vertex naming its part's matrix:
  `shaders/vp/palette.vp` is a worked example. An index that leads outside
  the array reads some other vector of the chip's memory. Older RadeonGL
  versions refuse such a program (`GL_INVALID_OPERATION`); ask
  `GL_MAX_PROGRAM_NATIVE_ADDRESS_REGISTERS_ARB` first.
- Parameters can be literals, `program.local`, `program.env`, and
  `state.matrix.{modelview, projection, mvp, texture[n]}` with `.inverse`,
  `.transpose` and `.invtrans`.
- `result.fogcoord` is accepted but reaches no pixel in v1.
- `result.pointsize` counts while `GL_VERTEX_PROGRAM_POINT_SIZE_ARB` is
  enabled (next paragraph).

**Point sizes and point sprites** (since RadeonGL 0.77). With
`GL_VERTEX_PROGRAM_POINT_SIZE_ARB` enabled -- `r2sEnable` and `glEnable`
set the same state, `glIsEnabled` reads it -- each point takes the size the
program writes to `result.pointsize`, in window pixels; disabled, or with a
program that does not write it, `glPointSize` counts. Point sprites
themselves are MiniGL calls and need no program:

```c
glEnable(GL_POINT_SPRITE_ARB);
glTexEnvi(GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, GL_TRUE); /* per unit */
glDrawArrays(GL_POINTS, 0, n);      /* the texture over every point */
```

s runs from left to right and t from top to bottom (in a framebuffer
object from bottom to top). `glGetString(GL_EXTENSIONS)` lists
`GL_ARB_point_sprite` where both features work. `shaders/vp/sprite.vp` is
a worked example. Under 2 x 2 supersampling the driver appends an
instruction that doubles the program's sizes; a program with no
instruction or temporary to spare draws them at half their size there.

**Fog under a program.** The fog factor comes from the TCL, and a program
replaces the TCL. With `GL_FOG` on, the R200 still mixes each pixel as
f x colour + (1 - f) x fog colour, with f taken from the secondary
colour's alpha. So a fogged program works f out itself (1 = no fog,
0 = the fog colour; linear: (end - d) / (end - start), d the eye
distance), clamps it to 0..1 and writes it to `result.color.secondary.w`.
A program that writes no secondary colour draws everything in the plain
fog colour while fog is on. Measured on the card with RadeonGL 0.61
(GLBench's `shader.vp.fog`); GLQuake for R200 68k 1.10's
`shaders/alerpf.vp` is a worked example.

`tools/vpcompile.py` refuses anything outside this, and gives the line
number. The library checks every blob again before it takes it, instruction
by instruction.

**Large programs.** `vpcompile.py --large` takes the hardware's 128
instructions and 192 parameters, with `program.local[0..191]` and
`program.env[0..191]`. A program over 64 instructions or over 96 parameters
is a large one. One that fits the smaller limits comes out the same with and
without the option. An older RadeonGL refuses a large program with
`GL_INVALID_OPERATION`, so a game asks first and brings a small one for the
other case:

```c
LONG instr, par;

r2sGetProgramivARB(GL_VERTEX_PROGRAM_ARB,
                   GL_MAX_PROGRAM_NATIVE_INSTRUCTIONS_ARB, &instr);
r2sGetProgramivARB(GL_VERTEX_PROGRAM_ARB,
                   GL_MAX_PROGRAM_NATIVE_PARAMETERS_ARB, &par);
if (instr >= 128 && par >= 192)
    /* large programs work */
```

A large program lies in the memory the fixed function keeps its own values
in. So its code and its parameters go to the card again in every frame,
after a `glClear` and after each draw of the fixed function or of another
program: some 1300 longwords for the largest. Draws in a row with the same
program send only the parameters that changed. Draw everything that uses it
in one go, and leave the option out where a program would fit without it.

**What a draw costs.** Since 0.74 only the parameters whose value changed
go to the card with a draw; all of them go after a clear, a buffer swap or
a change of program. Setting a parameter to the value it has costs nothing
on the bus.

Examples are in `shaders/vp/`:
- `transform.vp`
- `light1.vp`, one directional light
- `keyblend.vp`, GLQuake's keyframe blend done on the card
- `palette.vp`, 28 parts with a matrix each in one draw (needs 0.74)
- `largerows.vp`, a large program: 187 rows, one named by each vertex

### Fragment shaders

Fragment shaders take the extension's calls directly; there is nothing to
compile. Op1 to Op3 are macros over one array call:

```c
GLuint s = r2sGenFragmentShadersATI(1);

r2sBindFragmentShaderATI(s);
r2sBeginFragmentShaderATI();
r2sSampleMapATI(GL_REG_0_ATI, GL_TEXTURE0_ARB, GL_SWIZZLE_STR_ATI);
r2sColorFragmentOp2ATI(GL_MUL_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE,
                       GL_REG_0_ATI, GL_NONE, GL_NONE,
                       GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
r2sEndFragmentShaderATI();
r2sEnable(GL_FRAGMENT_SHADER_ATI);
```

Shader 0 is a shader too: with no shader bound, Begin/End define it, as in
Mesa.

v1 limits:
- 2D textures and cube maps. A cube map is read with the coordinates of
  its own unit (`SampleMap(GL_REG_n_ATI, GL_TEXTUREn_ARB, ...)`).
- A unit that the shader samples must have its texture enabled
  (`glEnable(GL_TEXTURE_2D)` on that unit) and bound.
- Texture coordinates reach the shader only for units with a texture
  enabled. The STR swizzles get r: 0 from `glTexCoord2f`, or what a vertex
  program writes to `result.texcoord[n].z`.
- Constants are 8 bits per component.

### Speed

A vertex program reads the vertices that RadeonGL's draw paths send, so
the fixed function's rules for speed apply unchanged:

- An unlocked `glDrawArrays` goes vertex by vertex (about 100,000
  vertices a second). Draw each model inside `glLockArraysEXT(0, n)` ...
  `glUnlockArraysEXT()`.
- A program that reads `vertex.normal` makes the layout a lit one, and a
  lit layout gets a place in the upload cache only by its arrays'
  addresses, under `glHint(GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST)`
  (`0x52474C01`). Without the hint, locked or not, every vertex crosses
  the bus again every frame. With it, the promise is that those arrays'
  bytes do not change while their addresses stay; `GL_FASTEST` forgets
  them all before a program refills one. Keep static models in arrays of
  their own, and animated ones out of the hint (or under
  `GL_RGL_DYNAMIC_ARRAYS_HINT`).

GLCel (`glsmoke/glcel.c`: banded light, ink outlines, fog; 2528 triangles
a frame at 640 x 480 on a Radeon 9200 behind a Mediator) ran at 8.1 fps
unlocked or locked without the hint, and at 55.8 fps locked with it.

## Inside

- `r2sshell.c` is the library. Every open of it opens `minigl.library`
  once more in the opener's own task, and every close closes it there
  (minigl counts opens per task). The first open takes RadeonGL's private
  interface (`lib/rglprog.h`) from the public port (`lib/rglport.h`,
  version 3), only when the port version, magic, interface version and
  size all match exactly.
- `r200shaders_lib.sfd` is the source of the client headers
  (`gmake r2s-headers` runs sfdc).
- `r200shaders.doc` is the AutoDoc of every call, extracted from the
  comment headers in `r2sshell.c` (`gmake r2s-autodoc`).
- The work happens in RadeonGL:
  - `src/core/vprog.c` sends both kinds of shader.
  - `src/core/fshader.c` compiles the fragment shader calls into register
    values.
  - `lib/rglprog.c` keeps the program objects.
- The contracts between the parts are `src/r200/r2pvs.h` (vertex) and
  `src/r200/r2afs.h` (pixel).
- A bound vertex program lives in the second banks of the PVS memory
  (instructions from 0x180, parameters from 0x100). The two banks are two
  stores, but what is written to the first (0x080, 0x000) lands in the
  second as well, at the same place (measured on the card). The fixed
  function writes its vectors to the first (matrices 0x080-0x0a3, materials
  0x0b0-0x0b7, lights and fog 0x028-0x05e) and reads the MVP at least from
  the second: a program of more than 8 instructions spoils it. Every
  activation therefore sends the code again, and a disable forgets the
  fixed function's vectors so the next fixed-function draw sends them
  (0.61).
- A large program (`src/core/vplarge.c`) uses both banks of what it needs
  more of, the first one written first.

Tests:
- Host (`gmake test`):
  - `test_pvs` and `test_afs` check the reference rasteriser.
  - `test_vprog` drives the library's own path (VProg_Load, the hooks'
    VProg_Prepare, the core's stream in the reference rasteriser and the
    checker), with a check for every fix of the 2026-12-03 audit.
  - `test_vplarge` runs large programs, small ones and the fixed function in
    turn, and `test_vplib` the calls and their limits.
  - `test_fshader` checks the fragment shader compiler.
  - `test_r200` checks the command checker.
  - `tools/test_vpcompile.py` checks the vertex program compiler.
- On the card: `glsmoke/glvprog.c` (GLVProg) and `glsmoke/glfprog.c`
  (GLFProg); `glsmoke/glvplarge.c` (GLVPLarge) for large programs. On the
  Radeon, no pixels read back is a failure.
- On the null card: `test/auto/GLVProgNull` and `test/auto/GLFProgNull`,
  whose frame dumps `build/host/r200view` renders.
