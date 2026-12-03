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

**Status:** branch `r200shaders` (December 2026), not released yet.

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
/* draw as usual: glBegin/glEnd, glDrawArrays, glDrawElements, glCallList */
r2sDisable(GL_VERTEX_PROGRAM_ARB);
```

v1 limits:
- 64 instructions, 96 parameters and 12 temporaries.
- Inputs are what MiniGL's vertices carry: `vertex.position` (xyz),
  `vertex.normal`, `vertex.color` (primary), and `vertex.texcoord[n].xy`
  of texture units that are enabled.
- No `ARL` or relative addressing.
- Parameters can be literals, `program.local`, `program.env`, and
  `state.matrix.{modelview, projection, mvp, texture[n]}` with `.inverse`,
  `.transpose` and `.invtrans`.

`tools/vpcompile.py` refuses anything outside this, and gives the line
number.

Examples are in `shaders/vp/`:
- `transform.vp`
- `light1.vp`, one directional light
- `keyblend.vp`, GLQuake's keyframe blend done on the card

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

v1 limits:
- 2D textures only.
- A unit that the shader samples must have its texture enabled
  (`glEnable(GL_TEXTURE_2D)` on that unit) and bound.
- Texture coordinates reach the shader only for units with a texture
  enabled.
- Constants are 8 bits per component.

## Inside

- `r2sshell.c` is the library. It opens `minigl.library` and takes
  RadeonGL's private interface (`lib/rglprog.h`) from the public port
  (`lib/rglport.h`, version 3). It does so only when the port version,
  magic, interface version and size all match exactly.
- `r200shaders_lib.sfd` is the source of the client headers
  (`gmake r2s-headers` runs sfdc).
- The work happens in RadeonGL:
  - `src/core/vprog.c` sends both kinds of shader.
  - `src/core/fshader.c` compiles the fragment shader calls into register
    values.
  - `lib/rglprog.c` keeps the program objects.
- The contracts between the parts are `src/r200/r2pvs.h` (vertex) and
  `src/r200/r2afs.h` (pixel).
- A bound vertex program lives in the second banks of the PVS memory
  (instructions from 0x180, parameters from 0x100), which the
  fixed-function path never writes.

Tests:
- Host (`gmake test`):
  - `test_pvs` and `test_afs` check the reference rasteriser.
  - `test_fshader` checks the fragment shader compiler.
  - `test_r200` checks the command checker.
  - `tools/test_vpcompile.py` checks the vertex program compiler.
- On the card: `glsmoke/glvprog.c` (GLVProg) and `glsmoke/glfprog.c`
  (GLFProg).
- On the null card: `test/auto/GLVProgNull` and `test/auto/GLFProgNull`,
  whose frame dumps `build/host/r200view` renders.
