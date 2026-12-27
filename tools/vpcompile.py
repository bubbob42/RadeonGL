#!/usr/bin/env python3
"""vpcompile.py -- ARB_vertex_program 1.0 text -> R200 PVS microcode (RVP blob).

A host tool: it compiles a vertex program into the four-dword instructions
of the R200's programmable vertex stream and packs them, with the parameter
bindings, the literal constants and the source text, into the big-endian
"RVP blob" defined in src/r200/r2pvs.h (THE CONTRACT; the constants below
mirror it and tools/test_vpcompile.py checks that they still do).

    python3 -I tools/vpcompile.py in.vp -o out.rvp
    python3 -I tools/vpcompile.py in.vp -o out.h --c-array NAME
    python3 -I tools/vpcompile.py in.vp -o out.rvp --disasm
    python3 -I tools/vpcompile.py in.vp -o out.rvp --large

A program has up to 64 instructions and 96 parameter vectors. --large lets
it have 128 and 192 (and program.local/env[0..191]): a "large program", for
RadeonGL from 2026-12-27 on (src/core/vplarge.c). An older one refuses it,
and it costs a program switch twice as much, so it is asked for and never
chosen for you; a program that fits without comes out the same with it.

The translation is a port of Mesa's r200_translate_vertex_program
(src/mesa/drivers/dri/r200/r200_vertprog.c, Mesa amber; Aapo Tahkola,
Roland Scheidegger, MIT licence): the special setups for POW, MOV/SWZ, MAD
(MAD_2), DP3, DPH, SUB, ABS, FLR and XPD, the scratch temporaries counted
down from the last one when two sources would need the same read port, the
default attribute values done by swizzling, and pos_end.  Three of Mesa's
setups are wrong for negated sources and are corrected here (DPH, FLR and
POW with both operands in one register); see the comments at each.

The v1 subset (anything else is refused with a line number):

  * "!!ARBvp1.0", OPTION ARB_position_invariant;
  * ATTRIB, PARAM (single and arrays), TEMP, OUTPUT, ALIAS, ADDRESS (one);
  * every instruction; relative addressing array[a.x + n], n -64..63: the
    whole array then lies in consecutive parameter vectors. An index that
    leads outside the array reads whatever lies there (undefined in ARB);
  * inputs: vertex.position, vertex.normal, vertex.color(.primary),
    vertex.texcoord[0..5] (only .x/.y -- the v1 vertex fetch carries two
    texture coordinate components); no secondary colour, fog coordinate,
    weights, matrix indices or generic attributes;
  * parameters: literals, program.local[0..95], program.env[0..95] (0..191
    with --large), state.matrix.{modelview(0),projection,mvp,texture[0..5]} with
    .inverse/.transpose/.invtrans and .row[n] (or whole matrices and
    row ranges in arrays); no other GL state;
  * outputs: result.position, result.color(.front)(.primary/.secondary),
    result.fogcoord (written as is: see the note at _out_key), result.pointsize,
    result.texcoord[0..5].

Python 3 standard library only.
"""

import argparse
import os
import re
import struct
import sys

# ---------------------------------------------------------------------------
# The contract (src/r200/r2pvs.h).  Same names and values as the header;
# tools/test_vpcompile.py compares every R2PVS_*/RVP_* name here with it.
# ---------------------------------------------------------------------------

R2PVS_MAX_INST = 128
R2PVS_MAX_PARAM = 192
# RVP v1: one bank of each, what minigl.library loads (r2pvs.h); the full
# banks only with large (--large), what its large programs may have
RVP_V1_MAX_INST = 64
RVP_V1_MAX_PARAM = 96
R2PVS_MAX_TEMPS = 12

R2PVS_OP_DOT = 1
R2PVS_OP_MUL = 2
R2PVS_OP_ADD = 3
R2PVS_OP_MAD = 4
R2PVS_OP_DST = 5
R2PVS_OP_FRC = 6
R2PVS_OP_MAX = 7
R2PVS_OP_MIN = 8
R2PVS_OP_SGE = 9
R2PVS_OP_SLT = 10
R2PVS_OP_ARL = 13
R2PVS_OP_EXP = 65
R2PVS_OP_LOG = 66
R2PVS_OP_EXP_E = 67
R2PVS_OP_LIT = 68
R2PVS_OP_POW = 69
R2PVS_OP_RCP = 70
R2PVS_OP_RSQ = 72
R2PVS_OP_EX2 = 75
R2PVS_OP_LG2 = 76
R2PVS_OP_MAD_2 = 128

R2PVS_OUT_CLASS_TMP = 0 << 8
R2PVS_OUT_CLASS_ADDR = 3 << 8
R2PVS_OUT_CLASS_POS = 4 << 8
R2PVS_OUT_CLASS_COLOR = 5 << 8
R2PVS_OUT_CLASS_TEXC = 6 << 8
R2PVS_OUT_CLASS_FOGC = 7 << 8
R2PVS_OUT_CLASS_POINTSIZE = 8 << 8
R2PVS_OUT_CLASS_MASK = 31 << 8
R2PVS_OUT_INDEX_SHIFT = 13
R2PVS_OUT_INDEX_MASK = 31 << 13
R2PVS_OUT_WRITE_X = 1 << 20
R2PVS_OUT_WRITE_Y = 1 << 21
R2PVS_OUT_WRITE_Z = 1 << 22
R2PVS_OUT_WRITE_W = 1 << 23
R2PVS_OUT_WRITE_ALL = 15 << 20

R2PVS_IN_CLASS_TMP = 0
R2PVS_IN_CLASS_ATTR = 1
R2PVS_IN_CLASS_PARAM = 2
R2PVS_IN_CLASS_NONE = 9
R2PVS_IN_CLASS_MASK = 31
R2PVS_IN_REL = 0x10
R2PVS_IN_INDEX_SHIFT = 5
R2PVS_IN_INDEX_MASK = 255 << 5
R2PVS_SEL_X = 0
R2PVS_SEL_Y = 1
R2PVS_SEL_Z = 2
R2PVS_SEL_W = 3
R2PVS_SEL_ZERO = 4
R2PVS_SEL_ONE = 5
R2PVS_SEL_MASK = 7
R2PVS_IN_X_SHIFT = 13
R2PVS_IN_Y_SHIFT = 16
R2PVS_IN_Z_SHIFT = 19
R2PVS_IN_W_SHIFT = 22
R2PVS_IN_NEG_X = 1 << 25
R2PVS_IN_NEG_Y = 1 << 26
R2PVS_IN_NEG_Z = 1 << 27
R2PVS_IN_NEG_W = 1 << 28

R2PVS_IN_POS = 0
R2PVS_IN_NORMAL = 1
R2PVS_IN_COLOR0 = 2
R2PVS_IN_COLOR1 = 3
R2PVS_IN_TEX0 = 6
R2PVS_IN_FOG = 15

RVP_MAGIC = 0x52565031
RVP_VERSION = 1
RVP_HDR_SIZE = 40

RVP_IN_POS = 1 << 0
RVP_IN_NORMAL = 1 << 1
RVP_IN_COLOR0 = 1 << 2
RVP_IN_COLOR1 = 1 << 3
RVP_IN_FOG = 1 << 4
RVP_IN_TEX0 = 1 << 8

RVP_OUT_POS = 1 << 0
RVP_OUT_COLOR0 = 1 << 1
RVP_OUT_COLOR1 = 1 << 2
RVP_OUT_FOGC = 1 << 3
RVP_OUT_PSIZE = 1 << 4
RVP_OUT_TEX0 = 1 << 8

RVP_BIND_CONST = 1
RVP_BIND_LOCAL = 2
RVP_BIND_ENV = 3
RVP_BIND_MATRIX = 4

RVP_MTX_MODELVIEW = 0
RVP_MTX_PROJECTION = 1
RVP_MTX_MVP = 2
RVP_MTX_TEXTURE0 = 3
RVP_MTXF_INVERSE = 0x10
RVP_MTXF_TRANSPOSE = 0x20

# Limits of the v1 subset that the header states in words, not #defines
MAX_LOCAL_ENV = 96          # program.local/env[0..95] (RVP_BIND_LOCAL/ENV)
MAX_LOCAL_ENV_LARGE = 192   # ... of a large program
MAX_TEX_UNITS = 6           # texcoord[0..5], texture[0..5]

# ---------------------------------------------------------------------------
# Errors
# ---------------------------------------------------------------------------


class CompileError(Exception):
    """A program outside the v1 subset, or not a valid program at all."""

    def __init__(self, line, msg):
        Exception.__init__(self, msg)
        self.line = line
        self.msg = msg

    def __str__(self):
        if self.line:
            return 'line %d: %s' % (self.line, self.msg)
        return self.msg


# ---------------------------------------------------------------------------
# The program as parsed (the IR).  tools/test_vpcompile.py evaluates this IR
# with the ARB semantics and compares it with the compiled microcode.
#
# A source operand (Src) has
#   kind  'attr'  ref = an input key: ('position',) ('normal',) ('color', 0)
#                       ('texcoord', n)
#         'temp'  ref = the temporary's declared name
#         'param' ref = a binding key: ('const', (x, y, z, w))
#                       ('local', a) ('env', a)
#                       ('matrix', name, unit, modifier, row) with name one
#                       of modelview/projection/mvp/texture and modifier
#                       None/'inverse'/'transpose'/'invtrans'
#                       ('rel', array, n): entry a.x + n of a PARAM array
#                       (Program.arrays[array] = its binding keys)
#   swz   four selectors, SEL_X..SEL_W, and SEL_ZERO/SEL_ONE (SWZ only)
#   neg   negate mask, bit 0 = x .. bit 3 = w (all or none except for SWZ)
# A destination (Dst) has kind 'temp' (ref = name) or 'output' (ref = an
# output key: ('position',) ('color', 0|1) ('texcoord', n) ('fogcoord',)
# ('pointsize',)) and a write mask (bit 0 = x .. bit 3 = w); ARL's has kind
# 'addr'.
# ---------------------------------------------------------------------------


class Src(object):
    __slots__ = ('kind', 'ref', 'swz', 'neg', 'line')

    def __init__(self, kind, ref, swz, neg, line):
        self.kind = kind
        self.ref = ref
        self.swz = list(swz)
        self.neg = neg
        self.line = line

    def __repr__(self):
        return 'Src(%r, %r, %r, %d)' % (self.kind, self.ref, self.swz, self.neg)


class Dst(object):
    __slots__ = ('kind', 'ref', 'mask', 'line')

    def __init__(self, kind, ref, mask, line):
        self.kind = kind
        self.ref = ref
        self.mask = mask
        self.line = line

    def __repr__(self):
        return 'Dst(%r, %r, %d)' % (self.kind, self.ref, self.mask)


class Instr(object):
    __slots__ = ('op', 'dst', 'srcs', 'line')

    def __init__(self, op, dst, srcs, line):
        self.op = op
        self.dst = dst
        self.srcs = srcs
        self.line = line

    def __repr__(self):
        return 'Instr(%s, %r, %r)' % (self.op, self.dst, self.srcs)


class Program(object):
    """parse() result: the instructions and the options."""

    def __init__(self):
        self.instrs = []
        self.position_invariant = False
        self.option_line = 0
        self.arrays = {}        # the arrays read relatively: name -> keys


# Operand shapes: 'v' vector (<swizzleSrcReg>), 's' scalar (<scalarSrcReg>).
# SWZ is parsed separately; ARL writes an address register.
OPCODES = {
    'ABS': 'v', 'FLR': 'v', 'FRC': 'v', 'LIT': 'v', 'MOV': 'v',
    'EX2': 's', 'EXP': 's', 'LG2': 's', 'LOG': 's', 'RCP': 's', 'RSQ': 's',
    'POW': 'ss', 'ARL': 's',
    'ADD': 'vv', 'DP3': 'vv', 'DP4': 'vv', 'DPH': 'vv', 'DST': 'vv',
    'MAX': 'vv', 'MIN': 'vv', 'MUL': 'vv', 'SGE': 'vv', 'SLT': 'vv',
    'SUB': 'vv', 'XPD': 'vv',
    'MAD': 'vvv',
    'SWZ': 'x',
}

RESERVED = set("""ABS ADD ADDRESS ALIAS ARL ATTRIB DP3 DP4 DPH DST END EX2
    EXP FLR FRC LG2 LIT LOG MAD MAX MIN MOV MUL OPTION OUTPUT PARAM POW RCP
    RSQ SGE SLT SUB SWZ TEMP XPD program result state vertex""".split())

_COMP = {'x': 0, 'y': 1, 'z': 2, 'w': 3}

# ---------------------------------------------------------------------------
# Lexer
# ---------------------------------------------------------------------------

_HEADER = '!!ARBvp1.0'

# A number must not swallow the ".." of a range: "row[0..3]".
_TOKEN_RE = re.compile(r'''
    (?P<ws>[ \t\n]+)
  | (?P<comment>\#[^\n]*)
  | (?P<num>(?:\d+\.(?!\.)\d*|\.\d+)(?:[eE][+-]?\d+)?|\d+[eE][+-]?\d+|\d+)
  | (?P<id>[A-Za-z_$][A-Za-z0-9_$]*)
  | (?P<punct>\.\.|[.,;\[\]{}=+\-])
''', re.X)


class Token(object):
    __slots__ = ('kind', 'text', 'line')

    def __init__(self, kind, text, line):
        self.kind = kind
        self.text = text
        self.line = line

    def __repr__(self):
        return 'Token(%s %r @%d)' % (self.kind, self.text, self.line)


def _tokenize(text):
    """The tokens after the header; text has '\n' line ends only."""
    toks = []
    line = 1
    pos = len(_HEADER)
    n = len(text)
    while pos < n:
        m = _TOKEN_RE.match(text, pos)
        if not m:
            raise CompileError(line, 'unexpected character %r' % text[pos])
        kind = m.lastgroup
        s = m.group(kind)
        if kind not in ('ws', 'comment'):
            toks.append(Token(kind, s, line))
        line += s.count('\n')
        pos = m.end()
    # the end of the program is reported on its last line with a token
    toks.append(Token('eof', '', toks[-1].line if toks else 1))
    return toks


# ---------------------------------------------------------------------------
# Parser
# ---------------------------------------------------------------------------


class _Sym(object):
    """A declared name.  kind: attrib, param, paramarray, temp, output."""
    __slots__ = ('kind', 'name', 'data', 'line')

    def __init__(self, kind, name, data, line):
        self.kind = kind
        self.name = name
        self.data = data
        self.line = line


class _Parser(object):

    def __init__(self, text, large=False):
        self.toks = _tokenize(text)
        self.max_local_env = MAX_LOCAL_ENV_LARGE if large else MAX_LOCAL_ENV
        self.i = 0
        self.syms = {}
        self.arl_seen = False
        self.prog = Program()

    # -- token helpers -----------------------------------------------------

    def peek(self, k=0):
        return self.toks[min(self.i + k, len(self.toks) - 1)]

    def next(self):
        t = self.toks[self.i]
        if t.kind != 'eof':
            self.i += 1
        return t

    def at(self, text, k=0):
        t = self.peek(k)
        return t.kind in ('punct', 'id') and t.text == text

    def expect(self, text, what=None):
        t = self.next()
        if t.text != text or t.kind not in ('punct', 'id'):
            raise CompileError(t.line, 'expected %s, found %s'
                               % (what or repr(text), _describe(t)))
        return t

    def expect_id(self, what):
        t = self.next()
        if t.kind != 'id':
            raise CompileError(t.line, 'expected %s, found %s'
                               % (what, _describe(t)))
        return t

    def expect_int(self, what):
        t = self.next()
        if t.kind != 'num' or not t.text.isdigit():
            raise CompileError(t.line, 'expected %s (an integer), found %s'
                               % (what, _describe(t)))
        return int(t.text), t.line

    # -- program -----------------------------------------------------------

    def parse(self):
        options_done = False
        while True:
            t = self.peek()
            if t.kind == 'eof':
                raise CompileError(t.line, 'missing END')
            if t.kind != 'id':
                raise CompileError(t.line, 'expected a statement, found %s'
                                   % _describe(t))
            w = t.text
            if w == 'END':
                # everything after END is ignored, as in Mesa
                break
            if w == 'OPTION':
                if options_done:
                    raise CompileError(t.line, 'OPTION must come before all '
                                       'other statements')
                self.parse_option()
                continue
            options_done = True
            if w == 'ATTRIB':
                self.parse_attrib()
            elif w == 'PARAM':
                self.parse_param()
            elif w == 'TEMP':
                self.parse_temp()
            elif w == 'OUTPUT':
                self.parse_output()
            elif w == 'ALIAS':
                self.parse_alias()
            elif w == 'ADDRESS':
                self.parse_address()
            elif w in OPCODES:
                self.parse_instruction()
            else:
                raise CompileError(t.line, 'unknown instruction or statement '
                                   '%r' % w)
            self.expect(';')
        return self.prog

    def parse_option(self):
        t = self.expect('OPTION')
        name = self.expect_id('an option name')
        if name.text != 'ARB_position_invariant':
            raise CompileError(name.line, 'OPTION %s is not supported (v1 '
                               'knows ARB_position_invariant only)' % name.text)
        if self.prog.position_invariant:
            raise CompileError(name.line, 'OPTION ARB_position_invariant '
                               'given twice')
        self.prog.position_invariant = True
        self.prog.option_line = t.line
        self.expect(';')

    # -- declarations ------------------------------------------------------

    def new_name(self):
        t = self.expect_id('a new variable name')
        if t.text in RESERVED:
            raise CompileError(t.line, '%r is a reserved word' % t.text)
        if t.text in self.syms:
            raise CompileError(t.line, '%r is already declared (line %d)'
                               % (t.text, self.syms[t.text].line))
        return t

    def parse_attrib(self):
        self.expect('ATTRIB')
        name = self.new_name()
        self.expect('=')
        key = self.parse_attr_binding()
        self.syms[name.text] = _Sym('attrib', name.text, key, name.line)

    def parse_temp(self):
        self.expect('TEMP')
        while True:
            name = self.new_name()
            self.syms[name.text] = _Sym('temp', name.text, None, name.line)
            if not self.at(','):
                break
            self.next()

    def parse_address(self):
        self.expect('ADDRESS')
        while True:
            name = self.new_name()
            if any(s.kind == 'address' for s in self.syms.values()):
                raise CompileError(name.line, 'the R200 has one address '
                                   'register')
            self.syms[name.text] = _Sym('address', name.text, None, name.line)
            if not self.at(','):
                break
            self.next()

    def parse_output(self):
        self.expect('OUTPUT')
        name = self.new_name()
        self.expect('=')
        key = self.parse_result_binding()
        self.syms[name.text] = _Sym('output', name.text, key, name.line)

    def parse_alias(self):
        self.expect('ALIAS')
        name = self.new_name()
        self.expect('=')
        t = self.expect_id('an established variable name')
        if t.text not in self.syms:
            raise CompileError(t.line, '%r is not declared' % t.text)
        # an alias is the same variable under another name
        self.syms[name.text] = self.syms[t.text]

    def parse_param(self):
        self.expect('PARAM')
        name = self.new_name()
        if self.at('['):
            self.next()
            size = None
            if not self.at(']'):
                size, sline = self.expect_int('an array size')
                if size < 1:
                    raise CompileError(sline, 'array size must be at least 1')
            self.expect(']')
            self.expect('=')
            self.expect('{')
            keys = []
            while True:
                keys.extend(self.parse_param_multiple_item())
                if not self.at(','):
                    break
                self.next()
            self.expect('}')
            if size is not None and size != len(keys):
                raise CompileError(name.line, 'array %r declared with %d '
                                   'entries but initialised with %d'
                                   % (name.text, size, len(keys)))
            self.syms[name.text] = _Sym('paramarray', name.text, keys,
                                        name.line)
        else:
            self.expect('=')
            key = self.parse_param_single_item(decl=True)
            self.syms[name.text] = _Sym('param', name.text, key, name.line)

    # -- bindings ----------------------------------------------------------

    def parse_attr_binding(self):
        """vertex.<item> -> an input key (v1 inputs only)."""
        t = self.expect('vertex')
        self.expect('.')
        item = self.expect_id('a vertex attribute')
        w = item.text
        if w == 'position':
            return ('position',)
        if w == 'normal':
            return ('normal',)
        if w == 'color':
            if self.at('.') and self.peek(1).text in ('primary', 'secondary'):
                self.next()
                ct = self.next()
                if ct.text == 'secondary':
                    raise CompileError(ct.line, 'v1: vertex.color.secondary '
                                       'is not fetched (only the primary '
                                       'colour is)')
            return ('color', 0)
        if w == 'texcoord':
            unit = self.opt_unit('texture coordinate set')
            return ('texcoord', unit)
        if w == 'fogcoord':
            raise CompileError(item.line, 'v1: vertex.fogcoord is not fetched')
        if w == 'attrib':
            raise CompileError(item.line, 'v1: generic attributes '
                               '(vertex.attrib[n]) are not supported')
        if w in ('weight', 'matrixindex'):
            raise CompileError(item.line, 'v1: vertex.%s (vertex blending) is '
                               'not supported' % w)
        raise CompileError(item.line, 'unknown vertex attribute vertex.%s' % w)

    def opt_unit(self, what):
        """An optional "[n]" with n < MAX_TEX_UNITS; 0 if absent."""
        if not self.at('['):
            return 0
        self.next()
        n, line = self.expect_int(what)
        if n >= MAX_TEX_UNITS:
            raise CompileError(line, '%s %d: the R200 has %d (0..%d)'
                               % (what, n, MAX_TEX_UNITS, MAX_TEX_UNITS - 1))
        self.expect(']')
        return n

    def parse_result_binding(self):
        """result.<item> -> an output key."""
        self.expect('result')
        self.expect('.')
        item = self.expect_id('a result binding')
        w = item.text
        if w == 'position':
            if self.prog.position_invariant:
                raise CompileError(item.line, 'result.position cannot be '
                                   'used with OPTION ARB_position_invariant')
            return ('position',)
        if w == 'color':
            index = 0
            if self.at('.') and self.peek(1).text in ('front', 'back'):
                self.next()
                face = self.next()
                if face.text == 'back':
                    raise CompileError(face.line, 'v1: back-facing colours '
                                       '(two-sided colour) are not supported')
            if self.at('.') and self.peek(1).text in ('primary', 'secondary'):
                self.next()
                if self.next().text == 'secondary':
                    index = 1
            return ('color', index)
        if w == 'fogcoord':
            return ('fogcoord',)
        if w == 'pointsize':
            return ('pointsize',)
        if w == 'texcoord':
            return ('texcoord', self.opt_unit('texture coordinate set'))
        raise CompileError(item.line, 'unknown result binding result.%s' % w)

    def parse_program_param(self, single):
        """program.local/env[a] (or [a..b] for arrays) -> list of keys."""
        self.expect('program')
        self.expect('.')
        t = self.expect_id('local or env')
        if t.text not in ('local', 'env'):
            raise CompileError(t.line, 'expected program.local or '
                               'program.env, found program.%s' % t.text)
        self.expect('[')
        a, aline = self.expect_int('a parameter number')
        b = a
        if self.at('..'):
            if single:
                raise CompileError(aline, 'a range program.%s[a..b] is only '
                                   'allowed in a PARAM array' % t.text)
            self.next()
            b, bline = self.expect_int('a parameter number')
            if b < a:
                raise CompileError(bline, 'range [%d..%d] runs backwards'
                                   % (a, b))
        if b >= self.max_local_env:
            raise CompileError(aline, 'program.%s[%d]: v1 has %d (0..%d)%s'
                               % (t.text, b, self.max_local_env,
                                  self.max_local_env - 1,
                                  _large_hint(self.max_local_env,
                                              MAX_LOCAL_ENV_LARGE)))
        self.expect(']')
        return [(t.text, k) for k in range(a, b + 1)]

    def parse_state(self, single):
        """state.matrix.* -> list of ('matrix', name, unit, mod, row) keys."""
        self.expect('state')
        self.expect('.')
        t = self.expect_id('a state item')
        if t.text != 'matrix':
            raise CompileError(t.line, 'state.%s is not supported in v1 (the '
                               'RVP format binds matrices only; pass other '
                               'state in program.local or program.env)'
                               % t.text)
        self.expect('.')
        nt = self.expect_id('a matrix name')
        name = nt.text
        unit = 0
        if name == 'modelview':
            if self.at('['):
                self.next()
                unit, uline = self.expect_int('a modelview matrix number')
                self.expect(']')
                if unit != 0:
                    raise CompileError(uline, 'v1: only modelview matrix 0 '
                                       '(no vertex blending)')
        elif name == 'texture':
            unit = self.opt_unit('texture matrix')
        elif name in ('projection', 'mvp'):
            pass
        elif name in ('palette', 'program'):
            raise CompileError(nt.line, 'state.matrix.%s is not supported in '
                               'v1' % name)
        else:
            raise CompileError(nt.line, 'unknown matrix state.matrix.%s'
                               % name)
        mod = None
        if self.at('.') and self.peek(1).text in ('inverse', 'transpose',
                                                  'invtrans'):
            self.next()
            mod = self.next().text
        rows = None
        if self.at('.') and self.peek(1).text == 'row':
            self.next()
            self.next()
            self.expect('[')
            a, aline = self.expect_int('a matrix row')
            b = a
            if self.at('..'):
                if single:
                    raise CompileError(aline, 'a row range is only allowed '
                                       'in a PARAM array')
                self.next()
                b, bline = self.expect_int('a matrix row')
                if b < a:
                    raise CompileError(bline, 'row range [%d..%d] runs '
                                       'backwards' % (a, b))
            if b > 3:
                raise CompileError(aline, 'matrix rows are 0..3')
            self.expect(']')
            rows = range(a, b + 1)
        if rows is None:
            if single:
                raise CompileError(nt.line, 'a whole matrix needs a PARAM '
                                   'array; here select one row with .row[n]')
            rows = range(4)
        return [('matrix', name, unit, mod, r) for r in rows]

    def parse_signed_number(self):
        neg = False
        if self.at('-') or self.at('+'):
            neg = self.next().text == '-'
        t = self.next()
        if t.kind != 'num':
            raise CompileError(t.line, 'expected a number, found %s'
                               % _describe(t))
        v = float(t.text)
        return -v if neg else v

    def parse_const_vector(self):
        """{x[, y[, z[, w]]]} with the defaults (0, 0, 0, 1)."""
        lt = self.expect('{')
        vals = [self.parse_signed_number()]
        while self.at(','):
            self.next()
            vals.append(self.parse_signed_number())
        self.expect('}')
        if len(vals) > 4:
            raise CompileError(lt.line, 'a constant vector has at most 4 '
                               'components')
        defaults = [0.0, 0.0, 0.0, 1.0]
        return ('const', tuple(vals + defaults[len(vals):]))

    def parse_param_single_item(self, decl):
        """<paramSingleItemDecl>/<paramSingleItemUse> -> a binding key."""
        t = self.peek()
        if self.at('state'):
            return self.parse_state(single=True)[0]
        if self.at('program'):
            return self.parse_program_param(single=True)[0]
        if self.at('{'):
            return self.parse_const_vector()
        if decl and (self.at('-') or self.at('+') or t.kind == 'num'):
            v = self.parse_signed_number()
            return ('const', (v, v, v, v))
        raise CompileError(t.line, 'expected a parameter binding, found %s'
                           % _describe(t))

    def parse_param_multiple_item(self):
        if self.at('state'):
            return self.parse_state(single=False)
        if self.at('program'):
            return self.parse_program_param(single=False)
        return [self.parse_param_single_item(decl=True)]

    # -- instructions ------------------------------------------------------

    def parse_instruction(self):
        t = self.next()
        op = t.text
        shape = OPCODES[op]
        dst = self.parse_dst()
        if (op == 'ARL') != (dst.kind == 'addr'):
            raise CompileError(t.line, 'ARL writes an address register, and '
                               'nothing else does')
        if op == 'ARL':
            self.arl_seen = True
        srcs = []
        if op == 'SWZ':
            self.expect(',')
            srcs.append(self.parse_swz_src())
        else:
            for kind in shape:
                self.expect(',')
                srcs.append(self.parse_src(scalar=(kind == 's')))
        self.prog.instrs.append(Instr(op, dst, srcs, t.line))

    def parse_dst(self):
        t = self.peek()
        if self.at('result'):
            dst = Dst('output', self.parse_result_binding(), 15, t.line)
        elif t.kind == 'id':
            self.next()
            sym = self.lookup(t)
            if sym.kind == 'temp':
                dst = Dst('temp', sym.name, 15, t.line)
            elif sym.kind == 'output':
                dst = Dst('output', sym.data, 15, t.line)
            elif sym.kind == 'address':
                # <maskedAddrReg>: the mask is written, and only .x exists
                self.expect('.')
                m = self.expect_id("the address register's component")
                if m.text != 'x':
                    raise CompileError(m.line, 'an address register has only '
                                       '.x')
                return Dst('addr', None, 1, t.line)
            else:
                raise CompileError(t.line, '%r is a%s %s and cannot be '
                                   'written' % (t.text,
                                                'n' if sym.kind == 'attrib'
                                                else '', _KINDNAME[sym.kind]))
        else:
            raise CompileError(t.line, 'expected a destination register, '
                               'found %s' % _describe(t))
        if self.at('.'):
            self.next()
            m = self.expect_id('a write mask')
            dst.mask = _parse_mask(m)
        return dst

    def lookup(self, t):
        sym = self.syms.get(t.text)
        if sym is None:
            if t.text in RESERVED:
                raise CompileError(t.line, 'unexpected %r' % t.text)
            raise CompileError(t.line, '%r is not declared' % t.text)
        return sym

    def parse_src_reg(self):
        """<srcReg> -> (kind, ref).  The caller handles sign and suffix."""
        t = self.peek()
        if self.at('vertex'):
            return 'attr', self.parse_attr_binding()
        if self.at('state') or self.at('program') or self.at('{'):
            return 'param', self.parse_param_single_item(decl=False)
        if t.kind == 'num':
            # <paramConstScalarUse>: an unsigned scalar, (X, X, X, X)
            self.next()
            v = float(t.text)
            return 'param', ('const', (v, v, v, v))
        if self.at('result'):
            raise CompileError(t.line, 'result registers are write-only')
        if t.kind != 'id':
            raise CompileError(t.line, 'expected a source register, found %s'
                               % _describe(t))
        self.next()
        sym = self.lookup(t)
        if sym.kind == 'attrib':
            return 'attr', sym.data
        if sym.kind == 'temp':
            return 'temp', sym.name
        if sym.kind == 'param':
            return 'param', sym.data
        if sym.kind == 'paramarray':
            if not self.at('['):
                raise CompileError(t.line, 'parameter array %r needs an index'
                                   % t.text)
            self.next()
            it = self.peek()
            if it.kind == 'id':
                return 'param', self.parse_relative(sym)
            idx, iline = self.expect_int('an array index')
            if idx >= len(sym.data):
                raise CompileError(iline, 'index %d is outside array %r '
                                   '(%d entries)' % (idx, t.text,
                                                     len(sym.data)))
            self.expect(']')
            return 'param', sym.data[idx]
        raise CompileError(t.line, '%r is an output and cannot be read'
                           % t.text)

    def parse_relative(self, array):
        """a.x, a.x + n or a.x - n, and the "]" -> ('rel', array, n)"""
        t = self.next()
        if self.lookup(t).kind != 'address':
            raise CompileError(t.line, 'relative addressing needs an ADDRESS '
                               'register, %r is none' % t.text)
        if not self.arl_seen:
            raise CompileError(t.line, 'the address register %r is read '
                               'before any ARL' % t.text)
        self.expect('.')
        c = self.expect_id("the address register's component")
        if c.text != 'x':
            raise CompileError(c.line, 'an address register has only .x')
        n = 0
        if self.at('+') or self.at('-'):
            neg = self.next().text == '-'
            n, line = self.expect_int('an offset')
            if neg:
                n = -n
            if not -64 <= n <= 63:
                raise CompileError(line, 'a relative offset is -64..63')
        self.expect(']')
        self.prog.arrays[array.name] = array.data
        return ('rel', array.name, n)

    def parse_src(self, scalar):
        first = self.peek()
        neg = False
        if self.at('-') or self.at('+'):
            neg = self.next().text == '-'
        kind, ref = self.parse_src_reg()
        if scalar:
            if not self.at('.'):
                raise CompileError(self.peek().line, 'a scalar operand needs '
                                   'a component suffix (.x, .y, .z or .w)')
            self.next()
            c = self.expect_id('a component')
            if c.text not in _COMP:
                raise CompileError(c.line, 'expected a component x, y, z or '
                                   'w, found %r' % c.text)
            swz = [_COMP[c.text]] * 4
        else:
            swz = [0, 1, 2, 3]
            if self.at('.'):
                self.next()
                s = self.expect_id('a swizzle')
                if len(s.text) not in (1, 4) or \
                        any(ch not in _COMP for ch in s.text):
                    raise CompileError(s.line, 'bad swizzle .%s (one or four '
                                       'of x, y, z, w)' % s.text)
                if len(s.text) == 1:
                    swz = [_COMP[s.text]] * 4
                else:
                    swz = [_COMP[ch] for ch in s.text]
        return Src(kind, ref, swz, 15 if neg else 0, first.line)

    def parse_swz_src(self):
        first = self.peek()
        if self.at('-') or self.at('+'):
            raise CompileError(first.line, 'SWZ takes the sign in its '
                               'extended swizzle, not before the register')
        kind, ref = self.parse_src_reg()
        if self.at('.'):
            raise CompileError(self.peek().line, 'SWZ takes no swizzle '
                               'suffix; the extended swizzle follows')
        swz = []
        neg = 0
        for c in range(4):
            self.expect(',')
            if self.at('-') or self.at('+'):
                if self.next().text == '-':
                    neg |= 1 << c
            t = self.next()
            if t.kind == 'num' and t.text in ('0', '1'):
                swz.append(R2PVS_SEL_ZERO if t.text == '0' else R2PVS_SEL_ONE)
            elif t.kind == 'id' and t.text in _COMP:
                swz.append(_COMP[t.text])
            else:
                raise CompileError(t.line, 'expected 0, 1, x, y, z or w in '
                                   'the extended swizzle, found %s'
                                   % _describe(t))
        return Src(kind, ref, swz, neg, first.line)


_KINDNAME = {'attrib': 'attribute', 'param': 'parameter',
             'paramarray': 'parameter array', 'temp': 'temporary',
             'output': 'output', 'address': 'address register'}


def _describe(t):
    if t.kind == 'eof':
        return 'the end of the program'
    return repr(t.text)


def _parse_mask(t):
    s = t.text
    mask = 0
    last = -1
    for ch in s:
        c = _COMP.get(ch)
        if c is None or c <= last:
            raise CompileError(t.line, 'bad write mask .%s (components of '
                               'xyzw, in that order)' % s)
        mask |= 1 << c
        last = c
    return mask


def _normalise(text):
    if isinstance(text, bytes):
        try:
            text = text.decode('ascii')
        except UnicodeDecodeError as e:
            line = text[:e.start].count(b'\n') + 1
            raise CompileError(line, 'the program text must be plain ASCII')
    for i, ch in enumerate(text):
        if ord(ch) > 126 or (ord(ch) < 32 and ch not in '\t\r\n'):
            raise CompileError(text[:i].count('\n') + 1, 'the program text '
                               'must be plain ASCII (found %r)' % ch)
    return text.replace('\r\n', '\n').replace('\r', '\n')


def _large_hint(limit, large):
    """What a refusal at a small program's limit adds: the way past it."""
    if limit >= large:
        return ''
    return (' (--large: %d, for a RadeonGL that takes large programs)' % large)


def parse(text, large=False):
    """ARB_vertex_program text (str or bytes) -> Program (the IR)."""
    text = _normalise(text)
    if not text.startswith(_HEADER):
        raise CompileError(1, 'a vertex program must begin with "%s"'
                           % _HEADER)
    prog = _Parser(text, large).parse()
    _check_v1_reads(prog)
    return prog


# ---------------------------------------------------------------------------
# v1 vertex fetch: which attribute components exist
# ---------------------------------------------------------------------------

_SCALAR_OPS = ('ARL', 'EX2', 'EXP', 'LG2', 'LOG', 'RCP', 'RSQ', 'POW')
_COMPONENTWISE = ('ABS', 'ADD', 'FLR', 'FRC', 'MAD', 'MAX', 'MIN', 'MOV',
                  'MUL', 'SGE', 'SLT', 'SUB', 'SWZ')


def components_read(ins, k):
    """The source components (0..3, the register's own, i.e. after the
    swizzle) that instruction ins uses from its source k, given its write
    mask.  ZERO/ONE selectors read nothing."""
    s = ins.srcs[k]
    lanes = [c for c in range(4) if ins.dst.mask >> c & 1]
    op = ins.op
    if op in _COMPONENTWISE:
        want = lanes
    elif op == 'DP3':
        want = [0, 1, 2]
    elif op == 'DP4':
        want = [0, 1, 2, 3]
    elif op == 'DPH':
        want = [0, 1, 2] if k == 0 else [0, 1, 2, 3]
    elif op == 'DST':
        # result = (1, s0.y * s1.y, s0.z, s1.w)
        want = []
        if 1 in lanes:
            want.append(1)
        if 2 in lanes and k == 0:
            want.append(2)
        if 3 in lanes and k == 1:
            want.append(3)
    elif op == 'XPD':
        # x = s0.y s1.z - s0.z s1.y; y = s0.z s1.x - s0.x s1.z;
        # z = s0.x s1.y - s0.y s1.x; w undefined
        need = {0: (1, 2), 1: (0, 2), 2: (0, 1)}
        want = sorted(set(c for l in lanes if l in need for c in need[l]))
    elif op == 'LIT':
        # y = max(s.x, 0); z needs s.x, s.y, s.w; x and w are constants
        want = []
        if 1 in lanes or 2 in lanes:
            want.append(0)
        if 2 in lanes:
            want.extend([1, 3])
    elif op in _SCALAR_OPS:
        want = [0]
    else:
        raise AssertionError(op)
    return sorted(set(s.swz[c] for c in want if s.swz[c] <= R2PVS_SEL_W))


def _check_v1_reads(prog):
    for ins in prog.instrs:
        for k, s in enumerate(ins.srcs):
            if s.kind == 'attr' and s.ref[0] == 'texcoord':
                bad = [c for c in components_read(ins, k) if c >= 2]
                if bad:
                    raise CompileError(ins.line, 'v1: only 2 texture '
                                       'coordinate components are fetched '
                                       '(this %s reads vertex.texcoord[%d].%s)'
                                       % (ins.op, s.ref[1],
                                          ''.join('xyzw'[c] for c in bad)))


# Attribute components the v1 fetch does not fill, and what a read of them
# becomes.  Mesa does this for the normal, the secondary colour and the fog
# coordinate ("hack up default attrib values as per spec as swizzling");
# RadeonGL's v1 fetch also carries the position as xyz only, so its w is
# replaced by ONE the same way (glVertex3's w).  The secondary colour and
# the fog coordinate are refused in v1; their entries keep Mesa's values.
INPUT_DEFAULTS = {
    R2PVS_IN_POS: {R2PVS_SEL_W: R2PVS_SEL_ONE},
    R2PVS_IN_NORMAL: {R2PVS_SEL_W: R2PVS_SEL_ONE},
    R2PVS_IN_COLOR1: {R2PVS_SEL_W: R2PVS_SEL_ZERO},
    R2PVS_IN_FOG: {R2PVS_SEL_Y: R2PVS_SEL_ZERO, R2PVS_SEL_Z: R2PVS_SEL_ZERO,
                   R2PVS_SEL_W: R2PVS_SEL_ONE},
}

# input key -> (PVS attribute register, RVP_IN_* bit)
def _input_reg(key):
    if key[0] == 'position':
        return R2PVS_IN_POS, RVP_IN_POS
    if key[0] == 'normal':
        return R2PVS_IN_NORMAL, RVP_IN_NORMAL
    if key[0] == 'color':
        return R2PVS_IN_COLOR0, RVP_IN_COLOR0
    if key[0] == 'texcoord':
        return R2PVS_IN_TEX0 + key[1], RVP_IN_TEX0 << key[1]
    raise AssertionError(key)


def _out_key(key):
    """output key -> (class|index bits of dword 0, RVP_OUT_* bit).

    result.fogcoord is written as the program computes it.  Mesa instead
    redirects it to a temporary and appends the fog factor computation for
    the current GL fog mode (EXP, EXP2, LINEAR, with state.fog.params), the
    R200 wanting a factor there; RVP v1 has no binding kind for the fog
    parameters nor a fog mode variant, so the core has to see to it."""
    k = key[0]
    if k == 'position':
        return R2PVS_OUT_CLASS_POS, RVP_OUT_POS
    if k == 'color':
        return (R2PVS_OUT_CLASS_COLOR | key[1] << R2PVS_OUT_INDEX_SHIFT,
                RVP_OUT_COLOR0 if key[1] == 0 else RVP_OUT_COLOR1)
    if k == 'texcoord':
        return (R2PVS_OUT_CLASS_TEXC | key[1] << R2PVS_OUT_INDEX_SHIFT,
                RVP_OUT_TEX0 << key[1])
    if k == 'fogcoord':
        return R2PVS_OUT_CLASS_FOGC, RVP_OUT_FOGC
    if k == 'pointsize':
        return R2PVS_OUT_CLASS_POINTSIZE, RVP_OUT_PSIZE
    raise AssertionError(key)


_MTX_CODE = {'modelview': RVP_MTX_MODELVIEW, 'projection': RVP_MTX_PROJECTION,
             'mvp': RVP_MTX_MVP, 'texture': RVP_MTX_TEXTURE0}
_MTX_FLAGS = {None: 0, 'inverse': RVP_MTXF_INVERSE,
              'transpose': RVP_MTXF_TRANSPOSE,
              'invtrans': RVP_MTXF_INVERSE | RVP_MTXF_TRANSPOSE}


# ---------------------------------------------------------------------------
# The translator: Mesa's r200_translate_vertex_program
# ---------------------------------------------------------------------------

# A resolved source: file (R2PVS_IN_CLASS_TMP/ATTR/PARAM), hardware index,
# the four selectors and the negate mask.  Mesa's prog_src_register.
class _HSrc(object):
    __slots__ = ('cls', 'index', 'swz', 'neg')

    def __init__(self, cls, index, swz, neg):
        self.cls = cls
        self.index = index
        self.swz = list(swz)
        self.neg = neg


_SEL_FIELD = 0xfff << R2PVS_IN_X_SHIFT
_ALL_ZERO = (R2PVS_SEL_ZERO << R2PVS_IN_X_SHIFT |
             R2PVS_SEL_ZERO << R2PVS_IN_Y_SHIFT |
             R2PVS_SEL_ZERO << R2PVS_IN_Z_SHIFT |
             R2PVS_SEL_ZERO << R2PVS_IN_W_SHIFT)
_XYZW = (R2PVS_SEL_X, R2PVS_SEL_Y, R2PVS_SEL_Z, R2PVS_SEL_W)
_NEG_ALL = 15


def make_op(op, dst_bits, mask):
    """MAKE_VSF_OP: dword 0."""
    return op | dst_bits | mask << 20


def make_src(index, sx, sy, sz, sw, cls, neg):
    """MAKE_VSF_SOURCE: dwords 1..3."""
    return (index << R2PVS_IN_INDEX_SHIFT | sx << R2PVS_IN_X_SHIFT |
            sy << R2PVS_IN_Y_SHIFT | sz << R2PVS_IN_Z_SHIFT |
            sw << R2PVS_IN_W_SHIFT | neg << 25 | cls)


def zero_src(s):
    """Mesa's ZERO_SRC_n (r2pvs.h R2PVS_ZERO): the same source with all
    four selectors ZERO, class, index and negates kept."""
    return (s & ~_SEL_FIELD) | _ALL_ZERO


def unused_src(s):
    """Mesa's UNUSED_SRC_n (r2pvs.h R2PVS_UNUSED): the same source with
    its class set to NONE."""
    return (s & ~15) | R2PVS_IN_CLASS_NONE


def t_src(s):
    return make_src(s.index, s.swz[0], s.swz[1], s.swz[2], s.swz[3], s.cls,
                    s.neg)


def t_src_scalar(s):
    c = s.swz[0]
    return make_src(s.index, c, c, c, c, s.cls, _NEG_ALL if s.neg else 0)


def t_src_plain(s):
    """The register unswizzled and not negated (the scratch copies)."""
    return make_src(s.index, R2PVS_SEL_X, R2PVS_SEL_Y, R2PVS_SEL_Z,
                    R2PVS_SEL_W, s.cls, 0)


def tmp_src(index, neg=0):
    return make_src(index, R2PVS_SEL_X, R2PVS_SEL_Y, R2PVS_SEL_Z, R2PVS_SEL_W,
                    R2PVS_IN_CLASS_TMP, neg)


def tmp_dst(index):
    return index << R2PVS_OUT_INDEX_SHIFT | R2PVS_OUT_CLASS_TMP


def _conflict(a, b):
    """Mesa's CMP_SRCS: one instruction reads at most one parameter vector
    and at most one attribute vector (one read port each)."""
    base = a.cls & ~R2PVS_IN_REL
    return base == b.cls & ~R2PVS_IN_REL and \
        (a.index != b.index or a.cls != b.cls) and \
        base in (R2PVS_IN_CLASS_PARAM, R2PVS_IN_CLASS_ATTR)


# The opcodes that go through Mesa's generic path (t_opcode)
_T_OPCODE = {
    'ADD': R2PVS_OP_ADD, 'DP4': R2PVS_OP_DOT, 'DST': R2PVS_OP_DST,
    'EX2': R2PVS_OP_EX2, 'EXP': R2PVS_OP_EXP, 'FRC': R2PVS_OP_FRC,
    'LG2': R2PVS_OP_LG2, 'LIT': R2PVS_OP_LIT, 'LOG': R2PVS_OP_LOG,
    'MAX': R2PVS_OP_MAX, 'MIN': R2PVS_OP_MIN, 'MUL': R2PVS_OP_MUL,
    'RCP': R2PVS_OP_RCP, 'RSQ': R2PVS_OP_RSQ, 'SGE': R2PVS_OP_SGE,
    'SLT': R2PVS_OP_SLT, 'ARL': R2PVS_OP_ARL,
}
# Mesa's SCALAR_FLAG ops among them: t_src_scalar replicates the component
_T_SCALAR = ('ARL', 'EX2', 'EXP', 'LG2', 'LOG', 'RCP', 'RSQ')


def _translate_one(op, dst, src, code):
    """Emit the hardware instructions for one ARB instruction.

    op, dst (dword-0 class/index bits, mask), src (list of _HSrc, the input
    defaults already applied).  Appends [op, s0, s1, s2] lists to code and
    returns the number of scratch temporaries used."""
    u_temp = R2PVS_MAX_TEMPS - 1
    n = len(src)

    def emit(a, b, c, d):
        code.append([a, b, c, d])

    def copy_to_temp(s):
        # ADD utemp.xyzw, reg.xyzw, reg.0000 -- then read utemp with the
        # original swizzle and negation
        s0 = t_src_plain(s)
        s1 = zero_src(s0)
        emit(make_op(R2PVS_OP_ADD, tmp_dst(u_temp), 15), s0, s1,
             unused_src(s1))
        return _HSrc(R2PVS_IN_CLASS_TMP, u_temp, s.swz, s.neg)

    if n == 3 and (_conflict(src[1], src[2]) or _conflict(src[0], src[2])):
        src[2] = copy_to_temp(src[2])
        u_temp -= 1
    if n >= 2 and _conflict(src[1], src[0]):
        src[0] = copy_to_temp(src[0])
        u_temp -= 1

    dbits, mask = dst

    if op == 'POW':
        # POW reads one source: the base in x, the exponent in z
        a, b = src
        if a.cls == b.cls and a.index == b.index:
            # Both in one register: a single POW.  Mesa negates with
            # src[0]'s mask here, which also flips the exponent when only
            # the base is negated (and ignores src[1]'s sign); the negate
            # bits are taken from each operand instead.
            neg = (1 if a.neg else 0) | (4 if b.neg else 0)
            s0 = make_src(a.index, a.swz[0], R2PVS_SEL_ZERO, b.swz[0],
                          R2PVS_SEL_ZERO, a.cls, neg)
            emit(make_op(R2PVS_OP_POW, dbits, mask), s0, unused_src(s0),
                 unused_src(s0))
        else:
            s0 = make_src(a.index, a.swz[0], R2PVS_SEL_ZERO, R2PVS_SEL_ZERO,
                          R2PVS_SEL_ZERO, a.cls, _NEG_ALL if a.neg else 0)
            s1 = make_src(b.index, R2PVS_SEL_ZERO, R2PVS_SEL_ZERO, b.swz[0],
                          R2PVS_SEL_ZERO, b.cls, _NEG_ALL if b.neg else 0)
            emit(make_op(R2PVS_OP_ADD, tmp_dst(u_temp), 15), s0, s1,
                 unused_src(s1))
            s0 = tmp_src(u_temp)
            emit(make_op(R2PVS_OP_POW, dbits, mask), s0, unused_src(s0),
                 unused_src(s0))
            u_temp -= 1

    elif op in ('MOV', 'SWZ'):
        # ADD dst, src, src.0000
        s0 = t_src(src[0])
        s1 = zero_src(s0)
        emit(make_op(R2PVS_OP_ADD, dbits, mask), s0, s1, unused_src(s1))

    elif op == 'MAD':
        # two read ports into temporary memory: three different
        # temporaries need the two-clock MAD_2
        a, b, c = src
        three = (a.cls == b.cls == c.cls == R2PVS_IN_CLASS_TMP and
                 a.index != b.index and a.index != c.index and
                 b.index != c.index)
        emit(make_op(R2PVS_OP_MAD_2 if three else R2PVS_OP_MAD, dbits, mask),
             t_src(a), t_src(b), t_src(c))

    elif op == 'DP3':
        # DOT with both w selectors ZERO
        a, b = src
        s0 = make_src(a.index, a.swz[0], a.swz[1], a.swz[2], R2PVS_SEL_ZERO,
                      a.cls, a.neg)
        s1 = make_src(b.index, b.swz[0], b.swz[1], b.swz[2], R2PVS_SEL_ZERO,
                      b.cls, b.neg)
        emit(make_op(R2PVS_OP_DOT, dbits, mask), s0, s1, unused_src(s1))

    elif op == 'DPH':
        # DOT with the first source's w selector ONE.  Mesa keeps that
        # source's negate mask whole, so a negated first operand gave
        # -s0.xyz . s1.xyz - s1.w; the spec's 1 is not negated: clear w.
        a, b = src
        s0 = make_src(a.index, a.swz[0], a.swz[1], a.swz[2], R2PVS_SEL_ONE,
                      a.cls, a.neg & 7)
        s1 = t_src(b)
        emit(make_op(R2PVS_OP_DOT, dbits, mask), s0, s1, unused_src(s1))

    elif op == 'SUB':
        # ADD with the second source's negation flipped
        a, b = src
        s1 = make_src(b.index, b.swz[0], b.swz[1], b.swz[2], b.swz[3], b.cls,
                      0 if b.neg else _NEG_ALL)
        emit(make_op(R2PVS_OP_ADD, dbits, mask), t_src(a), s1,
             unused_src(s1))

    elif op == 'ABS':
        # MAX(src, -src)
        a = src[0]
        s1 = make_src(a.index, a.swz[0], a.swz[1], a.swz[2], a.swz[3], a.cls,
                      0 if a.neg else _NEG_ALL)
        emit(make_op(R2PVS_OP_MAX, dbits, mask), t_src(a), s1,
             unused_src(s1))

    elif op == 'FLR':
        # FRC utemp, src; ADD dst, src, -utemp.  Mesa negates utemp only
        # when src is not negated ("Not 100% sure about this"): for a
        # negated source that gives -s + frc(-s), not floor(-s) =
        # -s - frc(-s).  utemp is always subtracted here.
        a = src[0]
        s0 = t_src(a)
        emit(make_op(R2PVS_OP_FRC, tmp_dst(u_temp), mask), s0,
             unused_src(s0), unused_src(unused_src(s0)))
        emit(make_op(R2PVS_OP_ADD, dbits, mask), t_src(a),
             tmp_src(u_temp, _NEG_ALL), unused_src(t_src(a)))
        u_temp -= 1

    elif op == 'XPD':
        # MUL utemp, s0.yzxw, s1.zxyw; MAD dst, -s1.yzxw, s0.zxyw, utemp
        a, b = src
        two = (a.cls == b.cls == R2PVS_IN_CLASS_TMP and a.index != b.index)
        s0 = make_src(a.index, a.swz[1], a.swz[2], a.swz[0], a.swz[3], a.cls,
                      a.neg)
        s1 = make_src(b.index, b.swz[2], b.swz[0], b.swz[1], b.swz[3], b.cls,
                      b.neg)
        emit(make_op(R2PVS_OP_MUL, tmp_dst(u_temp), mask), s0, s1,
             unused_src(s1))
        s0 = make_src(b.index, b.swz[1], b.swz[2], b.swz[0], b.swz[3], b.cls,
                      0 if b.neg else _NEG_ALL)
        s1 = make_src(a.index, a.swz[2], a.swz[0], a.swz[1], a.swz[3], a.cls,
                      a.neg)
        emit(make_op(R2PVS_OP_MAD_2 if two else R2PVS_OP_MAD, dbits, mask),
             s0, s1, tmp_src(u_temp))
        u_temp -= 1

    else:
        hw = _T_OPCODE[op]
        conv = t_src_scalar if op in _T_SCALAR else t_src
        s = [conv(x) for x in src]
        if n == 1:
            emit(make_op(hw, dbits, mask), s[0], unused_src(s[0]),
                 unused_src(unused_src(s[0])))
        else:
            emit(make_op(hw, dbits, mask), s[0], s[1], unused_src(s[1]))

    return (R2PVS_MAX_TEMPS - 1) - u_temp


def _mvp_prologue(line):
    """ARB_position_invariant: Mesa's _mesa_insert_mvp_code (DP4 form),
    four DP4 into result.position before the program."""
    out = []
    for i in range(4):
        dst = Dst('output', ('position',), 1 << i, line)
        s0 = Src('param', ('matrix', 'mvp', 0, None, i), _XYZW, 0, line)
        s1 = Src('attr', ('position',), _XYZW, 0, line)
        out.append(Instr('DP4', dst, [s0, s1], line))
    return out


class Compiled(object):
    """compile_program() result; blob() packs it."""

    def __init__(self):
        self.code = []          # [op, s0, s1, s2] per instruction
        self.pos_end = 0
        self.bindings = []      # (param, kind, a, b), by param
        self.consts = []        # (x, y, z, w) single floats as packed
        self.inputs = 0
        self.outputs = 0
        self.nparams = 0
        self.ntemps = 0
        self.text = b''

    def blob(self):
        return build_blob(self)


def _f32(v, line):
    try:
        return struct.unpack('>f', struct.pack('>f', v))[0]
    except (OverflowError, struct.error):
        raise CompileError(line, 'constant %r is outside the single '
                           'precision range' % v)


def compile_program(text, large=False):
    """ARB_vertex_program text (str or bytes) -> Compiled. Held to a small
    program's 64 instructions and 96 parameter vectors (every library loads
    it), or with large to the hardware's 128 and 192."""
    max_inst = R2PVS_MAX_INST if large else RVP_V1_MAX_INST
    max_param = R2PVS_MAX_PARAM if large else RVP_V1_MAX_PARAM
    if isinstance(text, str):
        raw = text.encode('ascii', 'replace')
    else:
        raw = bytes(text)
    prog = parse(text, large)
    instrs = list(prog.instrs)
    if prog.position_invariant:
        instrs = _mvp_prologue(prog.option_line) + instrs

    out = Compiled()
    out.text = raw

    # names -> hardware resources, in order of first use
    temps = {}
    params = {}             # binding key (or const bytes) -> index
    bindings = []
    consts = []
    const_index = {}

    def param_index(key, line):
        if key[0] == 'const':
            vals = tuple(_f32(v, line) for v in key[1])
            ident = ('const', struct.pack('>4f', *vals))
        else:
            ident = key
        if ident in params:
            return params[ident]
        p = len(bindings)
        if p >= max_param:
            raise CompileError(line, 'more than %d parameter vectors%s'
                               % (max_param,
                                  _large_hint(max_param, R2PVS_MAX_PARAM)))
        params[ident] = p
        if key[0] == 'const':
            if ident[1] not in const_index:
                const_index[ident[1]] = len(consts)
                consts.append(vals)
            bindings.append((p, RVP_BIND_CONST, const_index[ident[1]], 0))
        elif key[0] == 'local':
            bindings.append((p, RVP_BIND_LOCAL, key[1], 0))
        elif key[0] == 'env':
            bindings.append((p, RVP_BIND_ENV, key[1], 0))
        else:
            _, name, unit, mod, row = key
            bindings.append((p, RVP_BIND_MATRIX, _MTX_CODE[name] + unit,
                             row | _MTX_FLAGS[mod]))
        return p

    # arrays read relatively come first, whole and in one piece; an entry
    # that is another entry's binding too still has its own vector
    bases = {}
    for name in sorted(prog.arrays):
        keys = prog.arrays[name]
        bases[name] = len(bindings)
        for key in keys:
            ident = key if key[0] != 'const' else \
                ('const', struct.pack('>4f', *[_f32(v, 0) for v in key[1]]))
            first = params.pop(ident, None)
            param_index(key, 0)
            if first is not None:
                params[ident] = first

    def temp_index(name, line):
        if name not in temps:
            if len(temps) >= R2PVS_MAX_TEMPS:
                raise CompileError(line, 'more than %d temporaries are used'
                                   % R2PVS_MAX_TEMPS)
            temps[name] = len(temps)
        return temps[name]

    resolved = []
    reads_position = False
    writes_position = False
    for ins in instrs:
        hs = []
        for s in ins.srcs:
            if s.kind == 'temp':
                h = _HSrc(R2PVS_IN_CLASS_TMP, temp_index(s.ref, s.line),
                          s.swz, s.neg)
            elif s.kind == 'param' and s.ref[0] == 'rel':
                index = bases[s.ref[1]] + s.ref[2]
                if not 0 <= index < len(bindings):
                    raise CompileError(s.line, 'offset %d leads outside the '
                                       'parameters without the address '
                                       'register' % s.ref[2])
                h = _HSrc(R2PVS_IN_CLASS_PARAM | R2PVS_IN_REL, index, s.swz,
                          s.neg)
            elif s.kind == 'param':
                h = _HSrc(R2PVS_IN_CLASS_PARAM, param_index(s.ref, s.line),
                          s.swz, s.neg)
            else:
                reg, bit = _input_reg(s.ref)
                out.inputs |= bit
                if reg == R2PVS_IN_POS:
                    reads_position = True
                swz = list(s.swz)
                # the attribute's missing components as constants
                fix = INPUT_DEFAULTS.get(reg, {})
                for c in range(4):
                    swz[c] = fix.get(swz[c], swz[c])
                h = _HSrc(R2PVS_IN_CLASS_ATTR, reg, swz, s.neg)
            hs.append(h)
        d = ins.dst
        if d.kind == 'temp':
            dbits = tmp_dst(temp_index(d.ref, d.line))
        elif d.kind == 'addr':
            dbits = R2PVS_OUT_CLASS_ADDR
        else:
            dbits, bit = _out_key(d.ref)
            out.outputs |= bit
            if d.ref[0] == 'position':
                writes_position = True
        resolved.append((ins, (dbits, d.mask), hs))

    if not writes_position:
        raise CompileError(0, 'the program never writes result.position '
                           '(Mesa refuses that on the R200 too)')
    if not reads_position:
        raise CompileError(0, 'the program never reads vertex.position: the '
                           'R200 needs the position input (Mesa refuses '
                           'that too)')

    code = out.code
    ntemps = len(temps)
    for ins, dst, hs in resolved:
        used = _translate_one(ins.op, dst, hs, code)
        if ntemps + used > R2PVS_MAX_TEMPS:
            raise CompileError(ins.line, 'out of temporaries: %d used by the '
                               'program, %s needs %d more for its expansion '
                               '(%d in all)' % (ntemps, ins.op, used,
                                                R2PVS_MAX_TEMPS))
        if len(code) > max_inst:
            raise CompileError(ins.line, 'more than %d hardware instructions%s'
                               % (max_inst,
                                  _large_hint(max_inst, R2PVS_MAX_INST)))

    for ins in code:
        for k in range(4):
            ins[k] &= 0xffffffff
    # POS_END: the last instruction whose destination is result.position
    # (Mesa updates it on every such write)
    out.pos_end = max(i for i, ins in enumerate(code)
                      if ins[0] & R2PVS_OUT_CLASS_MASK == R2PVS_OUT_CLASS_POS)
    out.bindings = sorted(bindings)
    out.consts = consts
    out.nparams = len(bindings)
    out.ntemps = ntemps
    return out


# ---------------------------------------------------------------------------
# Output formats
# ---------------------------------------------------------------------------


def build_blob(c):
    """Compiled -> the RVP blob (bytes), big-endian."""
    hdr = [RVP_MAGIC,
           RVP_VERSION << 16 | RVP_HDR_SIZE,
           len(c.code) << 16 | c.nparams,
           c.pos_end << 16 | len(c.bindings),
           len(c.consts) << 16,
           c.inputs,
           c.outputs,
           len(c.text),
           0, 0]
    parts = [struct.pack('>10I', *hdr)]
    for ins in c.code:
        parts.append(struct.pack('>4I', *ins))
    for p, kind, a, b in c.bindings:
        parts.append(struct.pack('>2I', p << 16 | kind, a << 16 | b))
    for v in c.consts:
        parts.append(struct.pack('>4f', *v))
    parts.append(c.text)
    parts.append(b'\0' * (-len(c.text) % 4))
    return b''.join(parts)


def c_array(blob, name, source_name):
    """The blob as a C89 header: static const unsigned char NAME[]."""
    guard = re.sub(r'[^A-Z0-9_]', '_', name.upper()) + '_RVP_H'
    lines = ['/* %s -- generated by tools/vpcompile.py from %s; do not edit.'
             % (name, source_name),
             ' * An RVP blob (src/r200/r2pvs.h), %d bytes, big-endian. */'
             % len(blob),
             '',
             '#ifndef %s' % guard,
             '#define %s' % guard,
             '',
             'static const unsigned char %s[] = {' % name]
    for i in range(0, len(blob), 12):
        chunk = blob[i:i + 12]
        sep = ',' if i + 12 < len(blob) else ''
        lines.append('    ' + ', '.join('0x%02x' % b for b in chunk) + sep)
    lines += ['};', '', '#endif', '']
    return '\n'.join(lines)


_OPNAME = {R2PVS_OP_DOT: 'DOT', R2PVS_OP_MUL: 'MUL', R2PVS_OP_ADD: 'ADD',
           R2PVS_OP_MAD: 'MAD', R2PVS_OP_DST: 'DST', R2PVS_OP_FRC: 'FRC',
           R2PVS_OP_MAX: 'MAX', R2PVS_OP_MIN: 'MIN', R2PVS_OP_SGE: 'SGE',
           R2PVS_OP_SLT: 'SLT', R2PVS_OP_ARL: 'ARL', R2PVS_OP_EXP: 'EXP',
           R2PVS_OP_LOG: 'LOG', R2PVS_OP_EXP_E: 'EXP_E', R2PVS_OP_LIT: 'LIT',
           R2PVS_OP_POW: 'POW', R2PVS_OP_RCP: 'RCP', R2PVS_OP_RSQ: 'RSQ',
           R2PVS_OP_EX2: 'EX2', R2PVS_OP_LG2: 'LG2', R2PVS_OP_MAD_2: 'MAD_2'}
_OUTNAME = {R2PVS_OUT_CLASS_TMP: 'temp', R2PVS_OUT_CLASS_ADDR: 'addr',
            R2PVS_OUT_CLASS_POS: 'pos', R2PVS_OUT_CLASS_COLOR: 'color',
            R2PVS_OUT_CLASS_TEXC: 'texc', R2PVS_OUT_CLASS_FOGC: 'fogc',
            R2PVS_OUT_CLASS_POINTSIZE: 'psize'}
_INNAME = {R2PVS_IN_CLASS_TMP: 'temp', R2PVS_IN_CLASS_ATTR: 'attr',
           R2PVS_IN_CLASS_PARAM: 'param', R2PVS_IN_CLASS_NONE: 'none'}


def disassemble(c):
    """Compiled -> readable listing (for --disasm)."""
    lines = ['; %d instructions, pos_end %d, %d parameters, %d temporaries'
             % (len(c.code), c.pos_end, c.nparams, c.ntemps)]
    for i, (op, a, b, d) in enumerate(c.code):
        cls = op & R2PVS_OUT_CLASS_MASK
        idx = (op & R2PVS_OUT_INDEX_MASK) >> R2PVS_OUT_INDEX_SHIFT
        mask = ''.join('xyzw'[k] for k in range(4) if op >> (20 + k) & 1)
        dst = '%s[%d].%s' % (_OUTNAME.get(cls, '?%d' % (cls >> 8)), idx, mask)
        srcs = []
        for s in (a, b, d):
            sc = s & R2PVS_IN_CLASS_MASK & ~R2PVS_IN_REL
            si = (s & R2PVS_IN_INDEX_MASK) >> R2PVS_IN_INDEX_SHIFT
            sel = ''
            for k, sh in enumerate((R2PVS_IN_X_SHIFT, R2PVS_IN_Y_SHIFT,
                                    R2PVS_IN_Z_SHIFT, R2PVS_IN_W_SHIFT)):
                ch = 'xyzw01??'[s >> sh & 7]
                sel += ('-' + ch) if s >> (25 + k) & 1 else ch
            srcs.append('%s[%s%d].%s' % (_INNAME.get(sc, '?%d' % sc),
                                         'a0.x+' if s & R2PVS_IN_REL else '',
                                         si, sel))
        lines.append('%3d  %-6s %-14s %s' % (i, _OPNAME.get(op & 0xff, '?'),
                                             dst, ', '.join(srcs)))
    for p, kind, a, b in c.bindings:
        lines.append('; param %3d = %s' % (p, _binding_text(c, kind, a, b)))
    return '\n'.join(lines)


def _binding_text(c, kind, a, b):
    if kind == RVP_BIND_CONST:
        return 'const {%s}' % ', '.join('%g' % v for v in c.consts[a])
    if kind == RVP_BIND_LOCAL:
        return 'program.local[%d]' % a
    if kind == RVP_BIND_ENV:
        return 'program.env[%d]' % a
    names = {RVP_MTX_MODELVIEW: 'modelview', RVP_MTX_PROJECTION: 'projection',
             RVP_MTX_MVP: 'mvp'}
    name = names.get(a, 'texture[%d]' % (a - RVP_MTX_TEXTURE0))
    mod = {0: '', RVP_MTXF_INVERSE: '.inverse',
           RVP_MTXF_TRANSPOSE: '.transpose',
           RVP_MTXF_INVERSE | RVP_MTXF_TRANSPOSE: '.invtrans'}[b & 0x30]
    return 'state.matrix.%s%s.row[%d]' % (name, mod, b & 3)


# ---------------------------------------------------------------------------
# Command line
# ---------------------------------------------------------------------------


def main(argv=None):
    ap = argparse.ArgumentParser(
        description='Compile an ARB_vertex_program 1.0 into an R200 RVP blob '
                    '(src/r200/r2pvs.h).')
    ap.add_argument('input', help='the .vp program text')
    ap.add_argument('-o', '--output', required=True,
                    help='the .rvp blob to write (a C header with --c-array)')
    ap.add_argument('--c-array', metavar='NAME',
                    help='write a C89 header with static const unsigned char '
                         'NAME[] instead of the raw blob')
    ap.add_argument('--disasm', action='store_true',
                    help='also print the hardware instructions and bindings')
    ap.add_argument('--large', '--full-banks', action='store_true',
                    help='allow 128 instructions, 192 parameter vectors and '
                         'program.local/env[0..191] (a large program: '
                         'RadeonGL from 2026-12-27 on; without: 64, 96 and '
                         '0..95, for every RadeonGL)')
    args = ap.parse_args(argv)

    if args.c_array is not None and \
            not re.match(r'^[A-Za-z_][A-Za-z0-9_]*$', args.c_array):
        ap.error('--c-array NAME must be a C identifier')
    try:
        with open(args.input, 'rb') as f:
            text = f.read()
    except OSError as e:
        sys.stderr.write('vpcompile: %s: %s\n' % (args.input, e.strerror))
        return 1
    try:
        comp = compile_program(text, large=args.large)
    except CompileError as e:
        where = '%s:%d' % (args.input, e.line) if e.line else args.input
        sys.stderr.write('%s: error: %s\n' % (where, e.msg))
        return 1
    blob = comp.blob()
    if args.c_array is not None:
        data = c_array(blob, args.c_array,
                       os.path.basename(args.input)).encode('ascii')
    else:
        data = blob
    try:
        with open(args.output, 'wb') as f:
            f.write(data)
    except OSError as e:
        sys.stderr.write('vpcompile: %s: %s\n' % (args.output, e.strerror))
        return 1
    if args.disasm:
        sys.stdout.write(disassemble(comp) + '\n')
    return 0


if __name__ == '__main__':
    sys.exit(main())
