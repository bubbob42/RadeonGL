#!/usr/bin/env python3
"""make_sdk31.py -- build sdk/minigl-31 from the 29.1 SDK we ship.

minigl.library 31.0 (Dennis van der Boon's PiStormV3D, main 0879f9d,
2026-12-10) has a dispatch table of 275 slots, dispatch ABI 5. Its first 205
slots are 29.1's, unchanged (checked slot by slot, name and signature). The
70 after them are listed below: their ORDER and SIGNATURES are the interface
a 31.0 client is compiled against, so they are the facts this file has to
match. The header text written here is RadeonGL's own; nothing is copied
from the 31.0 headers (docs/plan-v31-2026-12.md, Q4).

What it writes (sdk/minigl-31 is generated: run this again after changing
it, never edit the output):
  sdk/minigl-31/                         a copy of sdk/minigl-29.1 with:
  .../libraries/minigl.h                 MINIGL_VERSION 31
  .../libraries/minigl_dispatch.h        the 70 slots appended to the table,
                                         GLintptr/GLsizeiptr, and one inline
                                         client wrapper per new slot
  .../mgl/gl31.h                         the tokens the new slots take
                                         (OpenGL registry values), included
                                         by the dispatch header

  python3 -I tools/make_sdk31.py
"""
import os
import re
import shutil
import sys

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(HERE, 'sdk', 'minigl-29.1')
DST = os.path.join(HERE, 'sdk', 'minigl-31')
INC = os.path.join('minigl-shared-library', 'include')

# Slots 206..275: (return type, slot name, parameters after the context or
# the whole list when the slot takes no context, GL names it is called by)
CTX = 'GLcontext context'
SLOTS = [
    # 206-214 GL_ARB_vertex_buffer_object, 215 glTexParameterf
    ('void', 'GLGenBuffers', 'GLsizei n, GLuint *buffers', 'ARB'),
    ('void', 'GLDeleteBuffers', 'GLsizei n, const GLuint *buffers', 'ARB'),
    ('GLboolean', 'GLIsBuffer', 'GLuint buffer', 'ARB'),
    ('void', 'GLBindBuffer', 'GLenum target, GLuint buffer', 'ARB'),
    ('void', 'GLBufferData', 'GLenum target, GLsizeiptr size, const GLvoid *data, GLenum usage', 'ARB'),
    ('void', 'GLBufferSubData', 'GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data', 'ARB'),
    ('void', 'GLGetBufferParameteriv', 'GLenum target, GLenum pname, GLint *params', 'ARB'),
    ('GLvoid *', 'GLMapBuffer', 'GLenum target, GLenum access', 'ARB'),
    ('GLboolean', 'GLUnmapBuffer', 'GLenum target', 'ARB'),
    ('void', 'GLTexParameterf', 'GLenum target, GLenum pname, GLfloat param', ''),
    # 216-232 GL_EXT_framebuffer_object
    ('GLboolean', 'GLIsRenderbuffer', 'GLuint renderbuffer', 'EXT'),
    ('void', 'GLBindRenderbuffer', 'GLenum target, GLuint renderbuffer', 'EXT'),
    ('void', 'GLDeleteRenderbuffers', 'GLsizei n, const GLuint *renderbuffers', 'EXT'),
    ('void', 'GLGenRenderbuffers', 'GLsizei n, GLuint *renderbuffers', 'EXT'),
    ('void', 'GLRenderbufferStorage', 'GLenum target, GLenum internalformat, GLsizei width, GLsizei height', 'EXT'),
    ('void', 'GLGetRenderbufferParameteriv', 'GLenum target, GLenum pname, GLint *params', 'EXT'),
    ('GLboolean', 'GLIsFramebuffer', 'GLuint framebuffer', 'EXT'),
    ('void', 'GLBindFramebuffer', 'GLenum target, GLuint framebuffer', 'EXT'),
    ('void', 'GLDeleteFramebuffers', 'GLsizei n, const GLuint *framebuffers', 'EXT'),
    ('void', 'GLGenFramebuffers', 'GLsizei n, GLuint *framebuffers', 'EXT'),
    ('GLenum', 'GLCheckFramebufferStatus', 'GLenum target', 'EXT'),
    ('void', 'GLFramebufferTexture1D', 'GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level', 'EXT'),
    ('void', 'GLFramebufferTexture2D', 'GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level', 'EXT'),
    ('void', 'GLFramebufferTexture3D', 'GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level, GLint zoffset', 'EXT'),
    ('void', 'GLFramebufferRenderbuffer', 'GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer', 'EXT'),
    ('void', 'GLGetFramebufferAttachmentParameteriv', 'GLenum target, GLenum attachment, GLenum pname, GLint *params', 'EXT'),
    ('void', 'GLGenerateMipmap', 'GLenum target', 'EXT'),
    # 233-236 the vector texture parameters
    ('void', 'GLTexParameterfv', 'GLenum target, GLenum pname, const GLfloat *params', ''),
    ('void', 'GLTexParameteriv', 'GLenum target, GLenum pname, const GLint *params', ''),
    ('void', 'GLGetTexParameterfv', 'GLenum target, GLenum pname, GLfloat *params', ''),
    ('void', 'GLGetTexParameteriv', 'GLenum target, GLenum pname, GLint *params', ''),
    # 237-251 GL_ARB_vertex_blend, GL_ARB_matrix_palette (names carry ARB)
    ('void', 'GLWeightbvARB', 'GLint size, const GLbyte *weights', ''),
    ('void', 'GLWeightsvARB', 'GLint size, const GLshort *weights', ''),
    ('void', 'GLWeightivARB', 'GLint size, const GLint *weights', ''),
    ('void', 'GLWeightfvARB', 'GLint size, const GLfloat *weights', ''),
    ('void', 'GLWeightdvARB', 'GLint size, const GLdouble *weights', ''),
    ('void', 'GLWeightubvARB', 'GLint size, const GLubyte *weights', ''),
    ('void', 'GLWeightusvARB', 'GLint size, const GLushort *weights', ''),
    ('void', 'GLWeightuivARB', 'GLint size, const GLuint *weights', ''),
    ('void', 'GLWeightPointerARB', 'GLint size, GLenum type, GLsizei stride, const GLvoid *pointer', ''),
    ('void', 'GLVertexBlendARB', 'GLint count', ''),
    ('void', 'GLCurrentPaletteMatrixARB', 'GLint index', ''),
    ('void', 'GLMatrixIndexubvARB', 'GLint size, const GLubyte *indices', ''),
    ('void', 'GLMatrixIndexusvARB', 'GLint size, const GLushort *indices', ''),
    ('void', 'GLMatrixIndexuivARB', 'GLint size, const GLuint *indices', ''),
    ('void', 'GLMatrixIndexPointerARB', 'GLint size, GLenum type, GLsizei stride, const GLvoid *pointer', ''),
    # 252-262 stencil, accumulation, ranged elements, colour tables
    ('void', 'GLStencilFunc', 'GLenum func, GLint ref, GLuint mask', ''),
    ('void', 'GLStencilOp', 'GLenum fail, GLenum zfail, GLenum zpass', ''),
    ('void', 'GLStencilMask', 'GLuint mask', ''),
    ('void', 'GLClearStencil', 'GLint s', ''),
    ('void', 'GLAccum', 'GLenum op, GLfloat value', ''),
    ('void', 'GLClearAccum', 'GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha', ''),
    ('void', 'GLDrawRangeElements', 'GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const GLvoid *indices', 'EXT'),
    ('void', 'GLColorSubTable', 'GLenum target, GLsizei start, GLsizei count, GLenum format, GLenum type, const GLvoid *data', 'EXT'),
    ('void', 'GLGetColorTable', 'GLenum target, GLenum format, GLenum type, GLvoid *table', 'EXT'),
    ('void', 'GLGetColorTableParameteriv', 'GLenum target, GLenum pname, GLint *params', 'EXT'),
    ('void', 'GLGetColorTableParameterfv', 'GLenum target, GLenum pname, GLfloat *params', 'EXT'),
    # 263-270 the pixel path, compressed and 3D textures
    ('void', 'GLRasterPos4f', 'GLfloat x, GLfloat y, GLfloat z, GLfloat w', ''),
    ('void', 'GLDrawPixels', 'GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid *pixels', ''),
    ('void', 'GLBitmap', 'GLsizei width, GLsizei height, GLfloat xorig, GLfloat yorig, GLfloat xmove, GLfloat ymove, const GLubyte *bitmap', ''),
    ('void', 'GLPixelZoom', 'GLfloat xfactor, GLfloat yfactor', ''),
    ('void', 'GLCompressedTexImage2D', 'GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height, GLint border, GLsizei imageSize, const GLvoid *data', 'ARB'),
    ('void', 'GLCompressedTexSubImage2D', 'GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLsizei imageSize, const GLvoid *data', 'ARB'),
    ('void', 'GLTexImage3D', 'GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLsizei depth, GLint border, GLenum format, GLenum type, const GLvoid *pixels', 'EXT'),
    ('void', 'GLTexSubImage3D', 'GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, const GLvoid *pixels', 'EXT'),
    # 271-275 clip planes, the logic op, the polygon stipple
    ('void', 'GLClipPlane', 'GLenum plane, const GLdouble *equation', ''),
    ('void', 'GLGetClipPlane', 'GLenum plane, GLdouble *equation', ''),
    ('void', 'GLLogicOp', 'GLenum opcode', ''),
    ('void', 'GLPolygonStipple', 'const GLubyte *mask', ''),
    ('void', 'GLGetPolygonStipple', 'GLubyte *mask', ''),
]
assert len(SLOTS) == 70

# Tokens the new slots take. Values: the OpenGL registry (glext.h / the
# extension specifications); only names gl.h does not define already are
# written (checked at generation time).
TOKENS = [
    # GL_ARB_vertex_buffer_object
    ('GL_ARRAY_BUFFER', 0x8892), ('GL_ELEMENT_ARRAY_BUFFER', 0x8893),
    ('GL_ARRAY_BUFFER_BINDING', 0x8894), ('GL_ELEMENT_ARRAY_BUFFER_BINDING', 0x8895),
    ('GL_VERTEX_ARRAY_BUFFER_BINDING', 0x8896), ('GL_NORMAL_ARRAY_BUFFER_BINDING', 0x8897),
    ('GL_COLOR_ARRAY_BUFFER_BINDING', 0x8898), ('GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING', 0x889A),
    ('GL_STREAM_DRAW', 0x88E0), ('GL_STREAM_READ', 0x88E1), ('GL_STREAM_COPY', 0x88E2),
    ('GL_STATIC_DRAW', 0x88E4), ('GL_STATIC_READ', 0x88E5), ('GL_STATIC_COPY', 0x88E6),
    ('GL_DYNAMIC_DRAW', 0x88E8), ('GL_DYNAMIC_READ', 0x88E9), ('GL_DYNAMIC_COPY', 0x88EA),
    ('GL_READ_ONLY', 0x88B8), ('GL_WRITE_ONLY', 0x88B9), ('GL_READ_WRITE', 0x88BA),
    ('GL_BUFFER_SIZE', 0x8764), ('GL_BUFFER_USAGE', 0x8765),
    ('GL_BUFFER_ACCESS', 0x88BB), ('GL_BUFFER_MAPPED', 0x88BC), ('GL_BUFFER_MAP_POINTER', 0x88BD),
    # GL_EXT_framebuffer_object
    ('GL_FRAMEBUFFER_EXT', 0x8D40), ('GL_RENDERBUFFER_EXT', 0x8D41),
    ('GL_FRAMEBUFFER_BINDING_EXT', 0x8CA6), ('GL_RENDERBUFFER_BINDING_EXT', 0x8CA7),
    ('GL_MAX_COLOR_ATTACHMENTS_EXT', 0x8CDF), ('GL_MAX_RENDERBUFFER_SIZE_EXT', 0x84E8),
    ('GL_COLOR_ATTACHMENT0_EXT', 0x8CE0), ('GL_DEPTH_ATTACHMENT_EXT', 0x8D00),
    ('GL_STENCIL_ATTACHMENT_EXT', 0x8D20),
    ('GL_FRAMEBUFFER_COMPLETE_EXT', 0x8CD5),
    ('GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EXT', 0x8CD6),
    ('GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT_EXT', 0x8CD7),
    ('GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS_EXT', 0x8CD9),
    ('GL_FRAMEBUFFER_INCOMPLETE_FORMATS_EXT', 0x8CDA),
    ('GL_FRAMEBUFFER_INCOMPLETE_DRAW_BUFFER_EXT', 0x8CDB),
    ('GL_FRAMEBUFFER_INCOMPLETE_READ_BUFFER_EXT', 0x8CDC),
    ('GL_FRAMEBUFFER_UNSUPPORTED_EXT', 0x8CDD),
    ('GL_INVALID_FRAMEBUFFER_OPERATION_EXT', 0x0506),
    ('GL_RENDERBUFFER_WIDTH_EXT', 0x8D42), ('GL_RENDERBUFFER_HEIGHT_EXT', 0x8D43),
    ('GL_RENDERBUFFER_INTERNAL_FORMAT_EXT', 0x8D44),
    ('GL_RENDERBUFFER_RED_SIZE_EXT', 0x8D50), ('GL_RENDERBUFFER_GREEN_SIZE_EXT', 0x8D51),
    ('GL_RENDERBUFFER_BLUE_SIZE_EXT', 0x8D52), ('GL_RENDERBUFFER_ALPHA_SIZE_EXT', 0x8D53),
    ('GL_RENDERBUFFER_DEPTH_SIZE_EXT', 0x8D54), ('GL_RENDERBUFFER_STENCIL_SIZE_EXT', 0x8D55),
    ('GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE_EXT', 0x8CD0),
    ('GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME_EXT', 0x8CD1),
    ('GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL_EXT', 0x8CD2),
    ('GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE_EXT', 0x8CD3),
    ('GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_3D_ZOFFSET_EXT', 0x8CD4),
    ('GL_STENCIL_INDEX1_EXT', 0x8D46), ('GL_STENCIL_INDEX4_EXT', 0x8D47),
    ('GL_STENCIL_INDEX8_EXT', 0x8D48), ('GL_STENCIL_INDEX16_EXT', 0x8D49),
    ('GL_DEPTH_COMPONENT16', 0x81A5), ('GL_DEPTH_COMPONENT24', 0x81A6),
    ('GL_DEPTH_COMPONENT32', 0x81A7),
    # texture parameters
    ('GL_TEXTURE_BORDER_COLOR', 0x1004), ('GL_CLAMP_TO_BORDER', 0x812D),
    # GL_ARB_vertex_blend, GL_ARB_matrix_palette
    ('GL_MAX_VERTEX_UNITS_ARB', 0x86A4), ('GL_ACTIVE_VERTEX_UNITS_ARB', 0x86A5),
    ('GL_WEIGHT_SUM_UNITY_ARB', 0x86A6), ('GL_VERTEX_BLEND_ARB', 0x86A7),
    ('GL_CURRENT_WEIGHT_ARB', 0x86A8), ('GL_WEIGHT_ARRAY_TYPE_ARB', 0x86A9),
    ('GL_WEIGHT_ARRAY_STRIDE_ARB', 0x86AA), ('GL_WEIGHT_ARRAY_SIZE_ARB', 0x86AB),
    ('GL_WEIGHT_ARRAY_POINTER_ARB', 0x86AC), ('GL_WEIGHT_ARRAY_ARB', 0x86AD),
    ('GL_MODELVIEW0_ARB', 0x1700), ('GL_MODELVIEW1_ARB', 0x850A),
    ('GL_MODELVIEW2_ARB', 0x8722), ('GL_MODELVIEW3_ARB', 0x8723),
    ('GL_MATRIX_PALETTE_ARB', 0x8840), ('GL_MAX_MATRIX_PALETTE_STACK_DEPTH_ARB', 0x8841),
    ('GL_MAX_PALETTE_MATRICES_ARB', 0x8842), ('GL_CURRENT_PALETTE_MATRIX_ARB', 0x8843),
    ('GL_MATRIX_INDEX_ARRAY_ARB', 0x8844), ('GL_CURRENT_MATRIX_INDEX_ARB', 0x8845),
    ('GL_MATRIX_INDEX_ARRAY_SIZE_ARB', 0x8846), ('GL_MATRIX_INDEX_ARRAY_TYPE_ARB', 0x8847),
    ('GL_MATRIX_INDEX_ARRAY_STRIDE_ARB', 0x8848), ('GL_MATRIX_INDEX_ARRAY_POINTER_ARB', 0x8849),
    # stencil
    ('GL_STENCIL_TEST', 0x0B90), ('GL_STENCIL_CLEAR_VALUE', 0x0B91),
    ('GL_STENCIL_FUNC', 0x0B92), ('GL_STENCIL_VALUE_MASK', 0x0B93),
    ('GL_STENCIL_FAIL', 0x0B94), ('GL_STENCIL_PASS_DEPTH_FAIL', 0x0B95),
    ('GL_STENCIL_PASS_DEPTH_PASS', 0x0B96), ('GL_STENCIL_REF', 0x0B97),
    ('GL_STENCIL_WRITEMASK', 0x0B98), ('GL_STENCIL_BITS', 0x0D57),
    ('GL_STENCIL_BUFFER_BIT', 0x00000400), ('GL_STENCIL_INDEX', 0x1901),
    ('GL_KEEP', 0x1E00), ('GL_REPLACE', 0x1E01), ('GL_INCR', 0x1E02), ('GL_DECR', 0x1E03),
    ('GL_INVERT', 0x150A),
    # EXT_stencil_wrap (GL 1.4's names too): the spec's values, not in 31.0's
    # gl.h as far as checked here (2026-12-12, RadeonGL M4)
    ('GL_INCR_WRAP_EXT', 0x8507), ('GL_DECR_WRAP_EXT', 0x8508),
    ('GL_INCR_WRAP', 0x8507), ('GL_DECR_WRAP', 0x8508),
    # accumulation
    ('GL_ACCUM', 0x0100), ('GL_LOAD', 0x0101), ('GL_RETURN', 0x0102),
    ('GL_MULT', 0x0103), ('GL_ADD', 0x0104),
    ('GL_ACCUM_BUFFER_BIT', 0x00000200), ('GL_ACCUM_CLEAR_VALUE', 0x0B80),
    ('GL_ACCUM_RED_BITS', 0x0D58), ('GL_ACCUM_GREEN_BITS', 0x0D59),
    ('GL_ACCUM_BLUE_BITS', 0x0D5A), ('GL_ACCUM_ALPHA_BITS', 0x0D5B),
    # glDrawRangeElements
    ('GL_MAX_ELEMENTS_VERTICES', 0x80E8), ('GL_MAX_ELEMENTS_INDICES', 0x80E9),
    # colour tables
    ('GL_COLOR_TABLE_FORMAT', 0x80D8), ('GL_COLOR_TABLE_WIDTH', 0x80D9),
    ('GL_COLOR_TABLE_RED_SIZE', 0x80DA), ('GL_COLOR_TABLE_GREEN_SIZE', 0x80DB),
    ('GL_COLOR_TABLE_BLUE_SIZE', 0x80DC), ('GL_COLOR_TABLE_ALPHA_SIZE', 0x80DD),
    # the pixel path
    ('GL_CURRENT_RASTER_POSITION', 0x0B07), ('GL_CURRENT_RASTER_POSITION_VALID', 0x0B08),
    ('GL_CURRENT_RASTER_COLOR', 0x0B04), ('GL_ZOOM_X', 0x0D16), ('GL_ZOOM_Y', 0x0D17),
    ('GL_BITMAP', 0x1A00),
    # compressed textures (GL_ARB_texture_compression, GL_EXT_texture_compression_s3tc)
    ('GL_COMPRESSED_RGB_S3TC_DXT1_EXT', 0x83F0), ('GL_COMPRESSED_RGBA_S3TC_DXT1_EXT', 0x83F1),
    ('GL_COMPRESSED_RGBA_S3TC_DXT3_EXT', 0x83F2), ('GL_COMPRESSED_RGBA_S3TC_DXT5_EXT', 0x83F3),
    ('GL_COMPRESSED_ALPHA', 0x84E9), ('GL_COMPRESSED_LUMINANCE', 0x84EA),
    ('GL_COMPRESSED_LUMINANCE_ALPHA', 0x84EB), ('GL_COMPRESSED_INTENSITY', 0x84EC),
    ('GL_COMPRESSED_RGB', 0x84ED), ('GL_COMPRESSED_RGBA', 0x84EE),
    ('GL_TEXTURE_COMPRESSED', 0x86A1), ('GL_TEXTURE_COMPRESSED_IMAGE_SIZE', 0x86A0),
    ('GL_NUM_COMPRESSED_TEXTURE_FORMATS', 0x86A2), ('GL_COMPRESSED_TEXTURE_FORMATS', 0x86A3),
    # 3D textures
    ('GL_TEXTURE_3D', 0x806F), ('GL_TEXTURE_BINDING_3D', 0x806A),
    ('GL_TEXTURE_DEPTH', 0x8071), ('GL_TEXTURE_WRAP_R', 0x8072),
    ('GL_MAX_3D_TEXTURE_SIZE', 0x8073), ('GL_PACK_SKIP_IMAGES', 0x806B),
    ('GL_PACK_IMAGE_HEIGHT', 0x806C), ('GL_UNPACK_SKIP_IMAGES', 0x806D),
    ('GL_UNPACK_IMAGE_HEIGHT', 0x806E),
    # clip planes
    ('GL_CLIP_PLANE0', 0x3000), ('GL_CLIP_PLANE1', 0x3001), ('GL_CLIP_PLANE2', 0x3002),
    ('GL_CLIP_PLANE3', 0x3003), ('GL_CLIP_PLANE4', 0x3004), ('GL_CLIP_PLANE5', 0x3005),
    ('GL_MAX_CLIP_PLANES', 0x0D32),
    # the logic op
    ('GL_COLOR_LOGIC_OP', 0x0BF2), ('GL_LOGIC_OP_MODE', 0x0BF0),
    ('GL_CLEAR', 0x1500), ('GL_AND', 0x1501), ('GL_AND_REVERSE', 0x1502), ('GL_COPY', 0x1503),
    ('GL_AND_INVERTED', 0x1504), ('GL_NOOP', 0x1505), ('GL_XOR', 0x1506), ('GL_OR', 0x1507),
    ('GL_NOR', 0x1508), ('GL_EQUIV', 0x1509), ('GL_OR_REVERSE', 0x150B),
    ('GL_COPY_INVERTED', 0x150C), ('GL_OR_INVERTED', 0x150D), ('GL_NAND', 0x150E),
    ('GL_SET', 0x150F),
    # the polygon stipple
    ('GL_POLYGON_STIPPLE', 0x0B42),
]


def gl_name(slot):
    return 'gl' + slot[2:]


def main():
    if os.path.exists(DST):
        shutil.rmtree(DST)
    shutil.copytree(SRC, DST, symlinks=True)
    inc = os.path.join(DST, INC)

    # libraries/minigl.h: the version a client opens
    p = os.path.join(inc, 'libraries', 'minigl.h')
    s = open(p, encoding='latin-1').read()
    s2 = s.replace('#define MINIGL_VERSION 29', '#define MINIGL_VERSION 31', 1)
    if s2 == s:
        sys.exit('make_sdk31: MINIGL_VERSION 29 not found in minigl.h')
    open(p, 'w', encoding='latin-1').write(s2)

    # mgl/gl31.h: tokens gl.h does not have
    gl = open(os.path.join(inc, 'mgl', 'gl.h'), encoding='latin-1').read()
    have = set(re.findall(r'#\s*define\s+(GL_\w+)', gl))
    lines = ['/*', ' * mgl/gl31.h -- the tokens of minigl.library 31.0\'s slots 206-275 that',
             ' * mgl/gl.h does not define. Values from the OpenGL registry. Generated',
             ' * by RadeonGL\'s tools/make_sdk31.py: do not edit.', ' */',
             '#ifndef MGL_GL31_H', '#define MGL_GL31_H', '',
             '#ifndef MGL_GL31_TYPES', '#define MGL_GL31_TYPES',
             'typedef long GLintptr;      /* GL_ARB_vertex_buffer_object: ptrdiff_t, 32 bits on the 68k */',
             'typedef long GLsizeiptr;', '#endif', '']
    written = 0
    for name, val in TOKENS:
        if name in have:
            continue
        lines.append('#define %-52s 0x%04X' % (name, val))
        written += 1
    lines += ['', '#endif /* MGL_GL31_H */', '']
    open(os.path.join(inc, 'mgl', 'gl31.h'), 'w', encoding='latin-1').write('\n'.join(lines))

    # libraries/minigl_dispatch.h: the slots, the include, the wrappers
    p = os.path.join(inc, 'libraries', 'minigl_dispatch.h')
    s = open(p, encoding='latin-1').read()
    m = re.search(r'\n(\s*)\}\s*MGLDispatchTable\s*;', s)
    if not m:
        sys.exit('make_sdk31: no end of MGLDispatchTable')
    decl = ['', '    /* minigl.library 31.0: slots 206-275, appended in 31.0\'s order',
            '     * (RadeonGL tools/make_sdk31.py). A 31 client opens version 31 and',
            '     * checks structSize >= sizeof(MGLDispatchTable). */']
    for ret, name, params, _ in SLOTS:
        decl.append('    %s (*%s)(%s, %s);' % (ret, name, CTX, params))
    s = s[:m.start()] + '\n'.join(decl) + s[m.start():]
    # gl31.h before the table (the types)
    m = re.search(r'\ntypedef\s+struct\s+MGLDispatchTable', s)
    s = s[:m.start()] + '\n#include <mgl/gl31.h>\n' + s[m.start():]
    # 29.1 wrapped glTexParameterf onto glTexParameteri's slot; in 31 it has
    # its own (215): an old wrapper of a name that gets a slot goes
    for _, name, _, _ in SLOTS:
        g = gl_name(name)
        s = re.sub(r'static __inline__ [^\n]*\bMGLD_%s\(.*?#define %s MGLD_%s\n\n?' % (g, g, g),
                   '', s, flags=re.S)
    # the client wrappers, at the end of the client-only block
    end = s.rfind('#endif /* !MINIGL_LIBRARY_BUILD */')
    if end < 0:
        sys.exit('make_sdk31: no client block end')
    wrap = ['', '/* minigl.library 31.0: wrappers for slots 206-275 (make_sdk31.py) */']
    for ret, name, params, suffix in SLOTS:
        args = ', '.join(re.findall(r'(\w+)\s*(?:,|$)', params))
        g = gl_name(name)
        call = 'MiniGLDispatch->%s(MGLD_CTX%s)' % (name, ', ' + args if args else '')
        body = ('    return %s;' % call) if ret != 'void' else ('    %s;' % call)
        wrap += ['static __inline__ %s MGLD_%s(%s)' % (ret, g, params), '{', body, '}',
                 '#undef %s' % g, '#define %s MGLD_%s' % (g, g)]
        if suffix and not g.endswith(suffix):
            wrap += ['#undef %s%s' % (g, suffix), '#define %s%s MGLD_%s' % (g, suffix, g)]
        wrap.append('')
    s = s[:end] + '\n'.join(wrap) + '\n' + s[end:]
    open(p, 'w', encoding='latin-1').write(s)
    print('make_sdk31: sdk/minigl-31 written, 70 slots, %d tokens in gl31.h' % written)


if __name__ == '__main__':
    main()
