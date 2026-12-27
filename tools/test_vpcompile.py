#!/usr/bin/env python3
"""test_vpcompile.py -- tools/vpcompile.py validated without hardware.

    python3 -I tools/test_vpcompile.py [-v]

Two evaluators run every test program on random vertices and GL state and
must agree:

  * ArbReference interprets the parsed program (vpcompile.parse, the IR)
    with the ARB_vertex_program 1.0 semantics, section 2.14.5 of the spec:
    attributes as the spec fills them (normal w = 1, texcoord r = 0,
    q = 1, the position's w = 1 because the v1 fetch carries xyz), state
    matrices resolved by name, undefined results (LG2 of x <= 0, XPD's w,
    temporaries never written, ...) as NaN, which the comparison skips.

  * PvsMachine decodes the RVP BLOB (nothing from the compiler but the
    bytes) and executes the four-dword PVS instructions as r2pvs.h encodes
    them: classes, indices, the ZERO/ONE selectors, negates, write masks,
    the opcodes.  Its constants come from parsing src/r200/r2pvs.h itself.
    It fills the parameter memory from the blob's bindings the way the core
    will (RVP_BIND_CONST/LOCAL/ENV/MATRIX), and the attribute registers the
    way the v1 fetch does: components the fetch does not carry (position w,
    normal w, texcoord z and w) and registers the program did not ask for
    hold NaN, so reading one shows.  It also enforces the hardware rules
    Mesa's translator encodes, and fails the test when one is broken:
      - at most one distinct parameter vector and one distinct attribute
        vector per instruction (CMP_SRCS: one read port each);
      - MAD with three different temporaries must be MAD_2;
      - the scalar ops (EX2 LG2 EXP LOG RCP RSQ EXP_E) need a replicated
        source (Mesa's t_src_scalar), the evaluator then reads its x;
      - an unused source slot is Mesa's filler, R2PVS_UNUSED of an earlier
        source of the instruction (the previous one, or src0); used slots
        are never class NONE;
      - temporaries 0..11, parameters below nparams, written outputs and
        pos_end agree with the header.
    Op semantics where the hardware is only known through Mesa: LIT reads
    the source as the spec's LIT does (Mesa does no special setup); POW
    reads the base from x and the exponent from z (Mesa's setup); EXP/LOG
    return the spec's four components from the replicated scalar; RSQ takes
    |x| as the spec does.

Tolerance.  Every program runs twice:
  * "exact" mode: PvsMachine computes in double like the reference; both
    must agree to 1e-9 * max(1, |ref|).  This is the discriminating run.
  * "hw" mode: every result is rounded to single precision, the full
    approximations (EX2 LG2 POW RCP RSQ, LIT's z, EXP_E) carry a
    deterministic relative error of up to 2^-21, and EXP's/LOG's z (the
    spec's "rough" approximations) keep only 11 bits (relative 2^-11 for
    EXP, absolute 2^-11 for LOG), the bounds of the spec.  Tolerance:
    2^-14 * max(1, |ref|) for programs without approximate ops, 2^-12 with
    full approximations, 2^-9 with EXP or LOG.

Besides: one test per instruction, the tricky cases, closed-form checks of
the parser's semantics and of the three example programs in shaders/vp/,
the RVP format, the C array output, the command line, the error messages,
and a fuzz run of random programs.
"""

import ast
import math
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import vpcompile as vpc  # noqa: E402

HEADER_PATH = os.path.join(ROOT, 'src', 'r200', 'r2pvs.h')
SHADER_DIR = os.path.join(ROOT, 'shaders', 'vp')
VPCOMPILE = os.path.join(HERE, 'vpcompile.py')

NAN = float('nan')
INF = float('inf')

# ===========================================================================
# r2pvs.h, read with a tiny constant-expression evaluator
# ===========================================================================


def _eval_c_expr(expr, known):
    """A C integer constant expression (shifts, |, &, ~, +, -, *, casts to
    unsigned long, names from known) -> int (unbounded; mask it)."""
    expr = expr.replace('(unsigned long)', '')
    expr = re.sub(r'\b(0[xX][0-9a-fA-F]+|\d+)[uUlL]+\b', r'\1', expr)
    tree = ast.parse(expr.strip(), mode='eval')

    def ev(n):
        if isinstance(n, ast.Expression):
            return ev(n.body)
        if isinstance(n, ast.Constant) and isinstance(n.value, int):
            return n.value
        if isinstance(n, ast.Name) and n.id in known:
            return known[n.id]
        if isinstance(n, ast.UnaryOp) and isinstance(n.op, ast.USub):
            return -ev(n.operand)
        if isinstance(n, ast.UnaryOp) and isinstance(n.op, ast.Invert):
            return ~ev(n.operand)
        if isinstance(n, ast.BinOp):
            a, b = ev(n.left), ev(n.right)
            ops = {ast.LShift: lambda: a << b, ast.BitOr: lambda: a | b,
                   ast.BitAnd: lambda: a & b, ast.Add: lambda: a + b,
                   ast.Sub: lambda: a - b, ast.Mult: lambda: a * b}
            for t, f in ops.items():
                if isinstance(n.op, t):
                    return f()
        raise ValueError(expr)
    return ev(tree)


def read_header(path=HEADER_PATH):
    """-> ({NAME: value} for the object-like #defines with a constant
    value, {NAME: (param, expression)} for one-parameter macros)."""
    with open(path) as f:
        text = f.read()
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    text = text.replace('\\\n', ' ')
    defs = {}
    funcs = {}
    for line in text.splitlines():
        m = re.match(r'\s*#\s*define\s+([A-Za-z0-9_]+)\(\s*([A-Za-z_]\w*)\s*\)'
                     r'\s+(.+?)\s*$', line)
        if m:
            funcs[m.group(1)] = (m.group(2), m.group(3))
            continue
        m = re.match(r'\s*#\s*define\s+([A-Za-z0-9_]+)\s+(.+?)\s*$', line)
        if m:
            try:
                defs[m.group(1)] = _eval_c_expr(m.group(2), defs)
            except (ValueError, SyntaxError):
                pass
    return defs, funcs


H, HF = read_header()


def header_macro(name, arg):
    """Evaluate the header's one-parameter macro name(arg), as 32 bits."""
    param, expr = HF[name]
    known = dict(H)
    known[param] = arg
    return _eval_c_expr(expr, known) & 0xffffffff

# ===========================================================================
# Numbers
# ===========================================================================


def f32(x):
    """x rounded to IEEE single precision (inf beyond its range)."""
    if math.isnan(x) or math.isinf(x):
        return x
    try:
        return struct.unpack('>f', struct.pack('>f', x))[0]
    except OverflowError:
        return math.copysign(INF, x)


def ffloor(x):
    if math.isnan(x) or math.isinf(x):
        return x
    return float(math.floor(x))


def exp2(x):
    if math.isnan(x):
        return NAN
    if x >= 1024:
        return INF
    if x < -1100:
        return 0.0
    return 2.0 ** x


def log2(x):
    """log2 for x > 0 (callers handle x <= 0)."""
    if math.isinf(x):
        return INF
    return math.log2(x)


def fmax(a, b):
    if math.isnan(a) or math.isnan(b):
        return NAN
    return a if a > b else b


def fmin(a, b):
    if math.isnan(a) or math.isnan(b):
        return NAN
    return b if a > b else a


def fsge(a, b):
    if math.isnan(a) or math.isnan(b):
        return NAN
    return 1.0 if a >= b else 0.0


def fslt(a, b):
    if math.isnan(a) or math.isnan(b):
        return NAN
    return 1.0 if a < b else 0.0


def fdiv(a, b):
    try:
        return a / b
    except ZeroDivisionError:
        return NAN
    except OverflowError:
        return math.copysign(INF, a) * math.copysign(1.0, b)


LIT_W_LIMIT = 128.0 - 1.0 / 65536      # the spec's (-128, +128) exclusive


def lit_power(y, w):
    """y^w for LIT, y >= 0 (0^0 = 1)."""
    if math.isnan(y) or math.isnan(w):
        return NAN
    if y == 0.0:
        if w == 0.0:
            return 1.0
        return 0.0 if w > 0 else INF
    return exp2(w * log2(y))


def lit(v):
    """The spec's LIT on a loaded operand (also the PVS LIT's semantics)."""
    x, y, z, w = v
    if math.isnan(x):
        return [1.0, NAN, NAN, 1.0]
    x = max(x, 0.0)
    if not math.isnan(y):
        y = max(y, 0.0)
    if not math.isnan(w):
        w = min(max(w, -LIT_W_LIMIT), LIT_W_LIMIT)
    zz = lit_power(y, w) if x > 0 else 0.0
    return [1.0, x, zz, 1.0]


def power(a, b):
    """ApproxPower(a, b) = 2^(b log2 a); undefined (NaN) for a <= 0."""
    if math.isnan(a) or math.isnan(b) or a <= 0:
        return NAN
    return exp2(b * log2(a))


def op_exp(x):
    if math.isnan(x) or math.isinf(x):
        return [NAN, NAN, NAN, 1.0]
    fl = ffloor(x)
    return [exp2(fl), x - fl, exp2(x), 1.0]


def op_log(x):
    x = abs(x)
    if math.isnan(x) or x == 0.0 or math.isinf(x):
        return [NAN, NAN, NAN, 1.0]
    fl = float(math.floor(math.log2(x)))
    return [fl, x / exp2(fl), math.log2(x), 1.0]


def op_lg2(x):
    if math.isnan(x) or x <= 0:
        return NAN
    return log2(x)


def op_rcp(x):
    if x == 0.0:
        return NAN
    return fdiv(1.0, x)


def op_rsq(x):
    x = abs(x)
    if x == 0.0 or math.isnan(x):
        return NAN
    return fdiv(1.0, math.sqrt(x))


# ===========================================================================
# Matrices (row-major lists of rows) and GL state
# ===========================================================================


def mat_mul(a, b):
    return [[sum(a[r][k] * b[k][c] for k in range(4)) for c in range(4)]
            for r in range(4)]


def mat_transpose(m):
    return [[m[c][r] for c in range(4)] for r in range(4)]


def mat_inverse(m):
    a = [list(row) + [1.0 if i == j else 0.0 for j in range(4)]
         for i, row in enumerate(m)]
    for col in range(4):
        piv = max(range(col, 4), key=lambda r: abs(a[r][col]))
        a[col], a[piv] = a[piv], a[col]
        p = a[col][col]
        a[col] = [v / p for v in a[col]]
        for r in range(4):
            if r != col:
                f = a[r][col]
                a[r] = [v - f * w for v, w in zip(a[r], a[col])]
    return [row[4:] for row in a]


def mat_vec(m, v):
    return [sum(m[r][k] * v[k] for k in range(4)) for r in range(4)]


class GLState(object):
    """The GL state a vertex program sees through its parameters."""

    def __init__(self, rng):
        def r(lo, hi):
            return f32(rng.uniform(lo, hi))

        def dominant(full):
            m = [[r(-1, 1) for _ in range(4)] for _ in range(4)]
            for i in range(4):
                m[i][i] = f32(m[i][i] + 3.0)
            if not full:
                m[3] = [0.0, 0.0, 0.0, 1.0]
                for i in range(3):
                    m[i][3] = r(-3, 3)
            return m
        self.modelview = dominant(False)
        x = r(0.5, 2)
        y = r(0.5, 2)
        n = r(0.5, 2)
        fa = f32(n + rng.uniform(5, 50))
        self.projection = [[f32(n / x), 0.0, 0.0, 0.0],
                           [0.0, f32(n / y), 0.0, 0.0],
                           [0.0, 0.0, f32(-(fa + n) / (fa - n)),
                            f32(-2 * fa * n / (fa - n))],
                           [0.0, 0.0, -1.0, 0.0]]
        self.texture = [dominant(True) for _ in range(6)]
        self.local = [[r(-4, 4) for _ in range(4)] for _ in range(96)]
        self.env = [[r(-4, 4) for _ in range(4)] for _ in range(96)]
        # [96..191], a large program's: from their own numbers, so that the
        # small programs' vertices stay what they were
        own = random.Random(repr(self.local[0]))
        for a in (self.local, self.env):
            a += [[f32(own.uniform(-4, 4)) for _ in range(4)]
                  for _ in range(96)]

    def base(self, name, unit):
        if name == 'modelview':
            return self.modelview
        if name == 'projection':
            return self.projection
        if name == 'mvp':
            return mat_mul(self.projection, self.modelview)
        if name == 'texture':
            return self.texture[unit]
        raise AssertionError(name)


class Vertex(object):
    """What the application specified: position and normal xyz, colour
    RGBA (unsigned bytes), two texture coordinates per unit."""

    def __init__(self, rng):
        def r(lo, hi):
            return f32(rng.uniform(lo, hi))
        self.position = [r(-4, 4) for _ in range(3)]
        self.normal = [r(-1, 1) for _ in range(3)]
        self.color = [rng.randint(0, 255) / 255.0 for _ in range(4)]
        self.texcoord = [[r(-4, 4) for _ in range(2)] for _ in range(6)]


# ===========================================================================
# The ARB reference evaluator (spec semantics, over vpcompile's IR)
# ===========================================================================


class ArbReference(object):

    def __init__(self, prog):
        self.prog = prog

    @staticmethod
    def attribute(key, vx):
        """Table X.2 with the v1 fetch: 3-component position (w = 1)."""
        if key[0] == 'position':
            return vx.position + [1.0]
        if key[0] == 'normal':
            return vx.normal + [1.0]
        if key[0] == 'color':
            return list(vx.color)
        if key[0] == 'texcoord':
            return vx.texcoord[key[1]] + [0.0, 1.0]
        raise AssertionError(key)

    @staticmethod
    def parameter(key, st):
        if key[0] == 'const':
            return list(key[1])
        if key[0] == 'local':
            return list(st.local[key[1]])
        if key[0] == 'env':
            return list(st.env[key[1]])
        _, name, unit, mod, row = key
        m = st.base(name, unit)
        if mod == 'inverse':
            m = mat_inverse(m)
        elif mod == 'transpose':
            m = mat_transpose(m)
        elif mod == 'invtrans':
            m = mat_transpose(mat_inverse(m))
        return list(m[row])

    def run(self, vx, st):
        """-> {output key: [4 values or None (not written)]}"""
        temps = {}
        outs = {}
        addr = [None]

        def load(s):
            if s.kind == 'attr':
                reg = self.attribute(s.ref, vx)
            elif s.kind == 'temp':
                reg = temps.get(s.ref, [NAN] * 4)
            else:
                key = s.ref
                if key[0] == 'rel':
                    arr = self.prog.arrays[key[1]]
                    n = addr[0] + key[2]
                    # outside the array ARB leaves the value undefined
                    key = arr[n] if 0 <= n < len(arr) else None
                reg = self.parameter(key, st) if key else [NAN] * 4
            v = []
            for c in range(4):
                sel = s.swz[c]
                x = reg[sel] if sel < 4 else (0.0 if sel == 4 else 1.0)
                if s.neg >> c & 1:
                    x = -x
                v.append(x)
            return v

        if self.prog.position_invariant:
            pos = vx.position + [1.0]
            outs[('position',)] = mat_vec(st.base('mvp', 0), pos)
        for ins in self.prog.instrs:
            ops = [load(s) for s in ins.srcs]
            if ins.op == 'ARL':
                addr[0] = int(ffloor(ops[0][0]))
                continue
            r = self.execute(ins.op, ops)
            if ins.dst.kind == 'temp':
                reg = temps.setdefault(ins.dst.ref, [NAN] * 4)
            else:
                reg = outs.setdefault(ins.dst.ref, [None] * 4)
            for c in range(4):
                if ins.dst.mask >> c & 1:
                    reg[c] = r[c]
        return outs

    @staticmethod
    def execute(op, ops):
        a = ops[0]
        b = ops[1] if len(ops) > 1 else None
        if op == 'ABS':
            return [abs(x) for x in a]
        if op == 'ADD':
            return [x + y for x, y in zip(a, b)]
        if op == 'SUB':
            return [x - y for x, y in zip(a, b)]
        if op == 'MUL':
            return [x * y for x, y in zip(a, b)]
        if op == 'MAD':
            return [x * y + z for x, y, z in zip(a, b, ops[2])]
        if op == 'MAX':
            return [fmax(x, y) for x, y in zip(a, b)]
        if op == 'MIN':
            return [fmin(x, y) for x, y in zip(a, b)]
        if op == 'SGE':
            return [fsge(x, y) for x, y in zip(a, b)]
        if op == 'SLT':
            return [fslt(x, y) for x, y in zip(a, b)]
        if op in ('MOV', 'SWZ'):
            return list(a)
        if op == 'DP3':
            return [a[0] * b[0] + a[1] * b[1] + a[2] * b[2]] * 4
        if op == 'DP4':
            return [a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]] * 4
        if op == 'DPH':
            return [a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + b[3]] * 4
        if op == 'DST':
            return [1.0, a[1] * b[1], a[2], b[3]]
        if op == 'XPD':
            return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
                    a[0] * b[1] - a[1] * b[0], NAN]
        if op == 'FLR':
            return [ffloor(x) for x in a]
        if op == 'FRC':
            return [x - ffloor(x) for x in a]
        if op == 'LIT':
            return lit(a)
        if op == 'EX2':
            return [exp2(a[0])] * 4
        if op == 'LG2':
            return [op_lg2(a[0])] * 4
        if op == 'EXP':
            return op_exp(a[0])
        if op == 'LOG':
            return op_log(a[0])
        if op == 'RCP':
            return [op_rcp(a[0])] * 4
        if op == 'RSQ':
            return [op_rsq(a[0])] * 4
        if op == 'POW':
            return [power(a[0], b[0])] * 4
        raise AssertionError(op)


# ===========================================================================
# The RVP blob, decoded independently
# ===========================================================================


class BlobError(AssertionError):
    pass


class Blob(object):

    def __init__(self, data):
        if len(data) % 4 or len(data) < H['RVP_HDR_SIZE']:
            raise BlobError('blob length %d' % len(data))

        def dw(i):
            return struct.unpack_from('>I', data, 4 * i)[0]
        self.data = data
        self.magic = dw(0)
        self.version = dw(1) >> 16
        self.hdr_size = dw(1) & 0xffff
        self.ninstr = dw(2) >> 16
        self.nparams = dw(2) & 0xffff
        self.pos_end = dw(3) >> 16
        self.nbind = dw(3) & 0xffff
        self.nconst = dw(4) >> 16
        self.inputs = dw(5)
        self.outputs = dw(6)
        self.text_len = dw(7)
        self.reserved = (dw(4) & 0xffff, dw(8), dw(9))
        if self.magic != H['RVP_MAGIC']:
            raise BlobError('magic %08x' % self.magic)
        if self.version != H['RVP_VERSION'] or \
                self.hdr_size != H['RVP_HDR_SIZE']:
            raise BlobError('version/header size')
        if self.reserved != (0, 0, 0):
            raise BlobError('reserved fields not 0')
        off = self.hdr_size
        self.code = [struct.unpack_from('>4I', data, off + 16 * i)
                     for i in range(self.ninstr)]
        off += 16 * self.ninstr
        self.bindings = []
        for i in range(self.nbind):
            d0, d1 = struct.unpack_from('>2I', data, off + 8 * i)
            self.bindings.append((d0 >> 16, d0 & 0xffff, d1 >> 16,
                                  d1 & 0xffff))
        off += 8 * self.nbind
        self.consts = [struct.unpack_from('>4f', data, off + 16 * i)
                       for i in range(self.nconst)]
        off += 16 * self.nconst
        self.text = data[off:off + self.text_len]
        pad = (-self.text_len) % 4
        if len(data) != off + self.text_len + pad:
            raise BlobError('blob length %d, sections say %d'
                            % (len(data), off + self.text_len + pad))
        if data[off + self.text_len:] != b'\0' * pad:
            raise BlobError('text padding is not NUL')
        self.text_offset = off


# ===========================================================================
# The PVS machine
# ===========================================================================


class HardwareRule(AssertionError):
    """The microcode breaks a rule of the R200 PVS (as Mesa encodes it)."""


OPS = {H['R2PVS_OP_DOT']: ('DOT', 2), H['R2PVS_OP_MUL']: ('MUL', 2),
       H['R2PVS_OP_ADD']: ('ADD', 2), H['R2PVS_OP_MAD']: ('MAD', 3),
       H['R2PVS_OP_DST']: ('DST', 2), H['R2PVS_OP_FRC']: ('FRC', 1),
       H['R2PVS_OP_MAX']: ('MAX', 2), H['R2PVS_OP_MIN']: ('MIN', 2),
       H['R2PVS_OP_SGE']: ('SGE', 2), H['R2PVS_OP_SLT']: ('SLT', 2),
       H['R2PVS_OP_EXP']: ('EXP', 1), H['R2PVS_OP_LOG']: ('LOG', 1),
       H['R2PVS_OP_EXP_E']: ('EXP_E', 1), H['R2PVS_OP_LIT']: ('LIT', 1),
       H['R2PVS_OP_POW']: ('POW', 1), H['R2PVS_OP_RCP']: ('RCP', 1),
       H['R2PVS_OP_RSQ']: ('RSQ', 1), H['R2PVS_OP_EX2']: ('EX2', 1),
       H['R2PVS_OP_LG2']: ('LG2', 1), H['R2PVS_OP_MAD_2']: ('MAD_2', 3),
       H['R2PVS_OP_ARL']: ('ARL', 1)}
SCALAR_OPS = ('ARL', 'EXP', 'LOG', 'EXP_E', 'RCP', 'RSQ', 'EX2', 'LG2')
FULL_APPROX = ('EX2', 'LG2', 'POW', 'RCP', 'RSQ', 'EXP_E')

OUT_POS = H['R2PVS_OUT_CLASS_POS'] >> 8
OUT_COLOR = H['R2PVS_OUT_CLASS_COLOR'] >> 8
OUT_TEXC = H['R2PVS_OUT_CLASS_TEXC'] >> 8
OUT_FOGC = H['R2PVS_OUT_CLASS_FOGC'] >> 8
OUT_PSIZE = H['R2PVS_OUT_CLASS_POINTSIZE'] >> 8
OUT_TMP = H['R2PVS_OUT_CLASS_TMP'] >> 8
OUT_ADDR = H['R2PVS_OUT_CLASS_ADDR'] >> 8


def out_bit(cls, idx):
    """(output class, index) -> RVP_OUT_* bit."""
    if cls == OUT_POS and idx == 0:
        return H['RVP_OUT_POS']
    if cls == OUT_COLOR and idx in (0, 1):
        return H['RVP_OUT_COLOR0'] if idx == 0 else H['RVP_OUT_COLOR1']
    if cls == OUT_TEXC and idx < 6:
        return H['RVP_OUT_TEX0'] << idx
    if cls == OUT_FOGC and idx == 0:
        return H['RVP_OUT_FOGC']
    if cls == OUT_PSIZE and idx == 0:
        return H['RVP_OUT_PSIZE']
    raise HardwareRule('bad output class %d index %d' % (cls, idx))


def attr_bit(reg):
    """PVS attribute register -> RVP_IN_* bit (None if no such input)."""
    table = {H['R2PVS_IN_POS']: H['RVP_IN_POS'],
             H['R2PVS_IN_NORMAL']: H['RVP_IN_NORMAL'],
             H['R2PVS_IN_COLOR0']: H['RVP_IN_COLOR0'],
             H['R2PVS_IN_COLOR1']: H['RVP_IN_COLOR1'],
             H['R2PVS_IN_FOG']: H['RVP_IN_FOG']}
    for n in range(6):
        table[H['R2PVS_IN_TEX0'] + n] = H['RVP_IN_TEX0'] << n
    return table.get(reg)


def output_key_to_pvs(key):
    if key[0] == 'position':
        return (OUT_POS, 0)
    if key[0] == 'color':
        return (OUT_COLOR, key[1])
    if key[0] == 'texcoord':
        return (OUT_TEXC, key[1])
    if key[0] == 'fogcoord':
        return (OUT_FOGC, 0)
    if key[0] == 'pointsize':
        return (OUT_PSIZE, 0)
    raise AssertionError(key)


def _perturb(v, bound, key):
    """A deterministic relative error in [-bound, bound] (hw mode)."""
    if math.isnan(v) or math.isinf(v) or v == 0.0:
        return v
    h = zlib.crc32(struct.pack('>d', key))
    return v * (1.0 + ((h % 2001) - 1000) / 1000.0 * bound)


def _rough_rel(v):
    """Keep 11 significant bits (relative error < 2^-11), truncating."""
    if math.isnan(v) or math.isinf(v) or v == 0.0:
        return v
    m, e = math.frexp(v)
    return math.ldexp(math.trunc(m * 2048) / 2048.0, e)


def _rough_abs(v):
    """Truncate to a multiple of 2^-11 (absolute error < 2^-11)."""
    if math.isnan(v) or math.isinf(v):
        return v
    return math.floor(v * 2048) / 2048.0


class PvsMachine(object):

    def __init__(self, blob_bytes, large=False):
        self.b = Blob(blob_bytes)
        self.large = large
        b = self.b
        if not 1 <= b.ninstr <= H['R2PVS_MAX_INST']:
            raise HardwareRule('%d instructions' % b.ninstr)
        if b.nparams > H['R2PVS_MAX_PARAM']:
            raise HardwareRule('%d parameters' % b.nparams)
        # every parameter vector 0..nparams-1 has exactly one binding
        seen = [p for p, _, _, _ in b.bindings]
        if sorted(seen) != list(range(b.nparams)):
            raise HardwareRule('bindings %r do not cover 0..%d exactly once'
                               % (seen, b.nparams - 1))
        for p, kind, a, bb in b.bindings:
            if kind == H['RVP_BIND_CONST']:
                ok = a < b.nconst and bb == 0
            elif kind in (H['RVP_BIND_LOCAL'], H['RVP_BIND_ENV']):
                ok = a < (192 if self.large else 96) and bb == 0
            elif kind == H['RVP_BIND_MATRIX']:
                ok = a <= H['RVP_MTX_TEXTURE0'] + 5 and \
                    (bb & ~(3 | H['RVP_MTXF_INVERSE'] |
                            H['RVP_MTXF_TRANSPOSE'])) == 0
            else:
                ok = False
            if not ok:
                raise HardwareRule('bad binding %r' % ((p, kind, a, bb),))

    # -- the core's side: parameters and attributes -------------------------

    def parameters(self, st):
        params = [[NAN] * 4 for _ in range(self.b.nparams)]
        for p, kind, a, bb in self.b.bindings:
            if kind == H['RVP_BIND_CONST']:
                params[p] = list(self.b.consts[a])
            elif kind == H['RVP_BIND_LOCAL']:
                params[p] = list(st.local[a])
            elif kind == H['RVP_BIND_ENV']:
                params[p] = list(st.env[a])
            else:
                if a == H['RVP_MTX_MODELVIEW']:
                    m = st.modelview
                elif a == H['RVP_MTX_PROJECTION']:
                    m = st.projection
                elif a == H['RVP_MTX_MVP']:
                    m = mat_mul(st.projection, st.modelview)
                else:
                    m = st.texture[a - H['RVP_MTX_TEXTURE0']]
                if bb & H['RVP_MTXF_INVERSE']:
                    m = mat_inverse(m)
                if bb & H['RVP_MTXF_TRANSPOSE']:
                    m = mat_transpose(m)
                params[p] = list(m[bb & 3])
        return params

    def attributes(self, vx):
        """The v1 fetch: only the inputs the header asks for; components
        it does not carry are NaN."""
        regs = [[NAN] * 4 for _ in range(16)]
        inp = self.b.inputs
        if inp & H['RVP_IN_POS']:
            regs[H['R2PVS_IN_POS']] = vx.position + [NAN]
        if inp & H['RVP_IN_NORMAL']:
            regs[H['R2PVS_IN_NORMAL']] = vx.normal + [NAN]
        if inp & H['RVP_IN_COLOR0']:
            regs[H['R2PVS_IN_COLOR0']] = list(vx.color)
        for n in range(6):
            if inp & H['RVP_IN_TEX0'] << n:
                regs[H['R2PVS_IN_TEX0'] + n] = vx.texcoord[n] + [NAN, NAN]
        return regs

    # -- decoding -------------------------------------------------------------

    @staticmethod
    def decode_src(s):
        cls = s & H['R2PVS_IN_CLASS_MASK']
        idx = (s & H['R2PVS_IN_INDEX_MASK']) >> H['R2PVS_IN_INDEX_SHIFT']
        sel = [(s >> sh) & H['R2PVS_SEL_MASK'] for sh in
               (H['R2PVS_IN_X_SHIFT'], H['R2PVS_IN_Y_SHIFT'],
                H['R2PVS_IN_Z_SHIFT'], H['R2PVS_IN_W_SHIFT'])]
        neg = (s >> 25) & 15
        return cls, idx, sel, neg

    # -- execution ------------------------------------------------------------

    def run(self, vx, st, hw=False):
        """-> {(class, index): [4 values or None]} for the outputs."""
        b = self.b
        params = self.parameters(st)
        attrs = self.attributes(vx)
        temps = [[NAN] * 4 for _ in range(H['R2PVS_MAX_TEMPS'])]
        outs = {}
        last_pos = None
        a0 = None
        REL = H['R2PVS_IN_REL']
        C_TMP = H['R2PVS_IN_CLASS_TMP']
        C_ATTR = H['R2PVS_IN_CLASS_ATTR']
        C_PARAM = H['R2PVS_IN_CLASS_PARAM']
        for i, (op, s0, s1, s2) in enumerate(b.code):
            where = 'instruction %d' % i
            if op & ~0x00f3ffff:
                raise HardwareRule('%s: reserved op bits set' % where)
            if (op & 0xff) not in OPS:
                raise HardwareRule('%s: unknown opcode %d' % (where, op & 0xff))
            name, nsrc = OPS[op & 0xff]
            dcls = (op & H['R2PVS_OUT_CLASS_MASK']) >> 8
            didx = (op & H['R2PVS_OUT_INDEX_MASK']) >> H['R2PVS_OUT_INDEX_SHIFT']
            mask = (op >> 20) & 15
            if mask == 0:
                raise HardwareRule('%s: empty write mask' % where)
            raw = (s0, s1, s2)
            srcs = []
            for k in range(3):
                cls, idx, sel, neg = self.decode_src(raw[k])
                if raw[k] & 0xe0000000:
                    raise HardwareRule('%s: reserved source bits' % where)
                if k >= nsrc:
                    # Mesa's filler, the only kind the card has been fed:
                    # an earlier source of this instruction, class NONE
                    # (R2PVS_UNUSED)
                    if raw[k] not in [header_macro('R2PVS_UNUSED', raw[j])
                                      for j in range(k)]:
                        raise HardwareRule('%s: unused source %d (%08x) is '
                                           'not R2PVS_UNUSED of an earlier '
                                           'one' % (where, k, raw[k]))
                    continue
                if cls == C_PARAM | REL:
                    if a0 is None:
                        raise HardwareRule('%s: A0 read before an ARL' % where)
                elif cls not in (C_TMP, C_ATTR, C_PARAM):
                    raise HardwareRule('%s: source %d has class %d'
                                       % (where, k, cls))
                if any(x > 5 for x in sel):
                    raise HardwareRule('%s: bad selector' % where)
                srcs.append((cls, idx, sel, neg))
            # read ports
            for c, what in ((C_PARAM, 'parameter'), (C_ATTR, 'attribute')):
                distinct = set((cls, idx) for cls, idx, _, _ in srcs
                               if cls & ~REL == c)
                if len(distinct) > 1:
                    raise HardwareRule('%s (%s): reads %d different %s '
                                       'vectors' % (where, name, len(distinct),
                                                    what))
            if name == 'MAD':
                t = set(idx for cls, idx, _, _ in srcs if cls == C_TMP)
                if sum(1 for cls, _, _, _ in srcs if cls == C_TMP) == 3 and \
                        len(t) == 3:
                    raise HardwareRule('%s: MAD with three different '
                                       'temporaries needs MAD_2' % where)
            if name in SCALAR_OPS:
                _, _, sel, neg = srcs[0]
                if len(set(sel)) != 1 or neg not in (0, 15):
                    raise HardwareRule('%s: %s source not replicated'
                                       % (where, name))
            vals = []
            for cls, idx, sel, neg in srcs:
                if cls == C_TMP:
                    if idx >= H['R2PVS_MAX_TEMPS']:
                        raise HardwareRule('%s: temporary %d' % (where, idx))
                    reg = temps[idx]
                elif cls == C_PARAM | REL:
                    if idx >= b.nparams:
                        raise HardwareRule('%s: relative base %d of %d'
                                           % (where, idx, b.nparams))
                    n = idx + a0
                    reg = params[n] if 0 <= n < b.nparams else [NAN] * 4
                elif cls == C_PARAM:
                    if idx >= b.nparams:
                        raise HardwareRule('%s: parameter %d of %d'
                                           % (where, idx, b.nparams))
                    reg = params[idx]
                else:
                    if any(x < 4 for x in sel):
                        bit = attr_bit(idx)
                        if bit is None or not b.inputs & bit:
                            raise HardwareRule('%s: reads attribute %d the '
                                               'header does not ask for'
                                               % (where, idx))
                    reg = attrs[idx]
                v = []
                for c in range(4):
                    x = reg[sel[c]] if sel[c] < 4 else \
                        (0.0 if sel[c] == 4 else 1.0)
                    if neg >> c & 1:
                        x = -x
                    v.append(x)
                vals.append(v)
            if (name == 'ARL') != (dcls == OUT_ADDR):
                raise HardwareRule('%s: ARL and A0 go together' % where)
            if name == 'ARL':
                if didx != 0 or mask != 1:
                    raise HardwareRule('%s: ARL writes A0.x' % where)
                a0 = int(ffloor(vals[0][0]))
                continue
            r = self.execute(name, vals, hw)
            if dcls == OUT_TMP:
                if didx >= H['R2PVS_MAX_TEMPS']:
                    raise HardwareRule('%s: writes temporary %d'
                                       % (where, didx))
                reg = temps[didx]
            else:
                if not b.outputs & out_bit(dcls, didx):
                    raise HardwareRule('%s: writes an output the header '
                                       'does not list' % where)
                reg = outs.setdefault((dcls, didx), [None] * 4)
                if dcls == OUT_POS:
                    last_pos = i
            for c in range(4):
                if mask >> c & 1:
                    reg[c] = r[c]
        written = 0
        for (cls, idx) in outs:
            written |= out_bit(cls, idx)
        if written != b.outputs:
            raise HardwareRule('header outputs %x, written %x'
                               % (b.outputs, written))
        if last_pos is None or last_pos != b.pos_end:
            raise HardwareRule('pos_end %d, last position write %r'
                               % (b.pos_end, last_pos))
        return outs

    @staticmethod
    def execute(name, v, hw):
        a = v[0]
        bb = v[1] if len(v) > 1 else None
        if name == 'DOT':
            r = [a[0] * bb[0] + a[1] * bb[1] + a[2] * bb[2] + a[3] * bb[3]] * 4
        elif name == 'MUL':
            r = [x * y for x, y in zip(a, bb)]
        elif name == 'ADD':
            r = [x + y for x, y in zip(a, bb)]
        elif name in ('MAD', 'MAD_2'):
            r = [x * y + z for x, y, z in zip(a, bb, v[2])]
        elif name == 'DST':
            r = [1.0, a[1] * bb[1], a[2], bb[3]]
        elif name == 'FRC':
            r = [x - ffloor(x) for x in a]
        elif name == 'MAX':
            r = [fmax(x, y) for x, y in zip(a, bb)]
        elif name == 'MIN':
            r = [fmin(x, y) for x, y in zip(a, bb)]
        elif name == 'SGE':
            r = [fsge(x, y) for x, y in zip(a, bb)]
        elif name == 'SLT':
            r = [fslt(x, y) for x, y in zip(a, bb)]
        elif name == 'EXP':
            r = op_exp(a[0])
            if hw:
                r[2] = _rough_rel(r[2])
        elif name == 'LOG':
            r = op_log(a[0])
            if hw:
                r[2] = _rough_abs(r[2])
        elif name == 'EXP_E':
            r = [math.exp(a[0]) if a[0] < 700 else INF] * 4
        elif name == 'LIT':
            r = lit(a)
            if hw:
                r[2] = _perturb(r[2], 2.0 ** -21, a[1] + a[3])
        elif name == 'POW':
            r = [power(a[0], a[2])] * 4         # base in x, exponent in z
        elif name == 'RCP':
            r = [op_rcp(a[0])] * 4
        elif name == 'RSQ':
            r = [op_rsq(a[0])] * 4
        elif name == 'EX2':
            r = [exp2(a[0])] * 4
        elif name == 'LG2':
            r = [op_lg2(a[0])] * 4
        else:
            raise AssertionError(name)
        if hw:
            if name in FULL_APPROX:
                r = [_perturb(x, 2.0 ** -21, a[0]) for x in r]
            r = [f32(x) for x in r]
        return r


# ===========================================================================
# Running both and comparing
# ===========================================================================

TOL_EXACT = 1e-9
TOL_HW_PLAIN = 2.0 ** -14
TOL_HW_APPROX = 2.0 ** -12
TOL_HW_ROUGH = 2.0 ** -9


def hw_tolerance(prog):
    ops = set(ins.op for ins in prog.instrs)
    if ops & set(('EXP', 'LOG')):
        return TOL_HW_ROUGH
    if ops & set(('EX2', 'LG2', 'POW', 'RCP', 'RSQ', 'LIT')):
        return TOL_HW_APPROX
    return TOL_HW_PLAIN


class Mismatch(AssertionError):
    pass


def compare(ref_outs, pvs_outs, tol, context):
    """Every output component the program writes must be written by the
    microcode, and agree where the reference is defined.  Returns the
    number of components compared."""
    n = 0
    for key, rv in ref_outs.items():
        pk = output_key_to_pvs(key)
        pv = pvs_outs.get(pk)
        if pv is None:
            raise Mismatch('%s: output %r not written' % (context, key))
        lanes = (0,) if key[0] in ('fogcoord', 'pointsize') else range(4)
        for c in range(4):
            if (rv[c] is None) != (pv[c] is None):
                raise Mismatch('%s: output %r lane %d written by one side '
                               'only' % (context, key, c))
        for c in lanes:
            r, p = rv[c], pv[c]
            if r is None or math.isnan(r):
                continue
            if p is None or math.isnan(p):
                raise Mismatch('%s: %r.%s ref %r, pvs %r'
                               % (context, key, 'xyzw'[c], r, p))
            if math.isinf(r) or math.isinf(p):
                ok = r == p
            else:
                ok = abs(p - r) <= tol * max(1.0, abs(r))
            if not ok:
                raise Mismatch('%s: %r.%s ref %r, pvs %r (tol %g)'
                               % (context, key, 'xyzw'[c], r, p, tol))
            n += 1
    for pk in pvs_outs:
        if pk not in [output_key_to_pvs(k) for k in ref_outs]:
            raise Mismatch('%s: microcode writes output %r the program does '
                           'not' % (context, pk))
    return n


def run_both(text, n=48, seed=1, setup=None, modes=(False, True),
             large=False):
    """Compile text, run both evaluators on n random vertices/states per
    mode.  setup(state, vertex, i) may set particular values.  Returns
    (blob, compared, possible) counts."""
    blob = vpc.compile_program(text, large=large).blob()
    prog = vpc.parse(text, large=large)
    ref = ArbReference(prog)
    pvs = PvsMachine(blob, large)
    rng = random.Random(seed)
    compared = 0
    possible = 0
    for i in range(n):
        st = GLState(rng)
        vx = Vertex(rng)
        if setup:
            setup(st, vx, i)
        r = ref.run(vx, st)
        for hw in modes:
            p = pvs.run(vx, st, hw=hw)
            tol = hw_tolerance(prog) if hw else TOL_EXACT
            compared += compare(r, p, tol, 'vertex %d %s' %
                                (i, 'hw' if hw else 'exact'))
            possible += sum(1 for key, v in r.items()
                            for c in ((0,) if key[0] in ('fogcoord',
                                                         'pointsize')
                                      else range(4)) if v[c] is not None)
    return blob, compared, possible


# A frame for the per-instruction programs: a valid program needs to read
# vertex.position and write result.position.
def frame(body, decl=''):
    return ('!!ARBvp1.0\n'
            'TEMP r0, r1, r2, r3;\n' + decl +
            'MOV result.position, vertex.position;\n'
            'MOV r0, program.local[0];\n'
            'MOV r1, program.env[1];\n'
            'MUL r2, vertex.normal, program.local[2];\n' + body + '\nEND\n')


class Base(unittest.TestCase):

    def check(self, text, n=48, seed=1, setup=None, min_ratio=0.25,
              large=False):
        blob, compared, possible = run_both(text, n, seed, setup, large=large)
        self.assertGreater(compared, 0)
        self.assertGreaterEqual(compared, min_ratio * possible,
                                'too few defined results to compare')
        return Blob(blob)

    def check_body(self, body, **kw):
        return self.check(frame(body), **kw)

    def assertError(self, text, line, fragment, large=False):
        with self.assertRaises(vpc.CompileError) as cm:
            vpc.compile_program(text, large=large)
        e = cm.exception
        self.assertIn(fragment, e.msg)
        self.assertEqual(e.line, line, 'line of %r' % e.msg)


def opnames(blob):
    return [OPS[op & 0xff][0] for op, _, _, _ in blob.code]


# ===========================================================================
# The contract
# ===========================================================================


class TestContract(unittest.TestCase):

    def test_constants_match_header(self):
        names = [n for n in dir(vpc) if n.startswith(('R2PVS_', 'RVP_'))]
        self.assertGreater(len(names), 80)
        for n in names:
            self.assertIn(n, H, '%s is not in r2pvs.h' % n)
            self.assertEqual(getattr(vpc, n), H[n], n)

    def test_fillers_match_header_macros(self):
        # R2PVS_UNUSED / R2PVS_ZERO (Mesa's UNUSED_SRC_n / ZERO_SRC_n)
        rng = random.Random(5)
        samples = [0, 0xffffffff, 0x00d10002] + \
            [rng.getrandbits(29) for _ in range(500)]
        for s in samples:
            self.assertEqual(vpc.unused_src(s) & 0xffffffff,
                             header_macro('R2PVS_UNUSED', s), hex(s))
            self.assertEqual(vpc.zero_src(s) & 0xffffffff,
                             header_macro('R2PVS_ZERO', s), hex(s))

    def test_mov_uses_mesa_fillers(self):
        c = vpc.compile_program('!!ARBvp1.0\nMOV result.position, '
                                'vertex.position;\nEND\n').code
        op, s0, s1, s2 = c[0]
        self.assertEqual(op & 0xff, H['R2PVS_OP_ADD'])
        self.assertEqual(s1, header_macro('R2PVS_ZERO', s0))
        self.assertEqual(s2, header_macro('R2PVS_UNUSED', s1))

    def test_relative(self):
        c = vpc.compile_program(
            '!!ARBvp1.0\nADDRESS a;\nPARAM m[] = { program.local[4..6] };\n'
            'ARL a.x, vertex.texcoord[0].x;\n'
            'DP4 result.position.x, m[a.x + 1], vertex.position;\n'
            'MOV result.position.yzw, vertex.position;\nEND\n').code
        self.assertEqual(c[0][0], H['R2PVS_OP_ARL'] |
                         H['R2PVS_OUT_CLASS_ADDR'] | H['R2PVS_OUT_WRITE_X'])
        self.assertEqual(c[1][1] & 0x1fff, 1 << 5 | H['R2PVS_IN_REL'] |
                         H['R2PVS_IN_CLASS_PARAM'])

    def test_pos_end_is_last_position_write(self):
        c = vpc.compile_program(
            '!!ARBvp1.0\nTEMP t;\nMOV result.position, vertex.position;\n'
            'MOV t, vertex.color;\nMOV result.position.w, t.x;\n'
            'MOV result.color, t;\nEND\n')
        self.assertEqual(c.pos_end, 2)

    def test_header_constants_all_mirrored(self):
        # every encoding/format constant of the header is in the compiler
        # (the control registers and memory addresses are the core's)
        skip = re.compile(r'^R2PVS_(PROG|PARAM|BANK|SE_|VAP_|CNTL_)|'
                          r'^R2PVS_MAX_ARRAYS$|^R2PVS_H$')
        for n in H:
            if n.startswith(('R2PVS_', 'RVP_')) and not skip.match(n):
                self.assertTrue(hasattr(vpc, n), '%s not mirrored' % n)


# ===========================================================================
# One test per instruction
# ===========================================================================


class TestInstructions(Base):

    def test_abs(self):
        self.check_body('ABS result.color, r0;\n'
                        'ABS result.texcoord[1], -program.local[1].wzyx;\n'
                        'ABS result.texcoord[2], -vertex.normal;\n'
                        'ABS result.texcoord[3].xy, -vertex.texcoord[0].yxyx;')

    def test_add(self):
        b = self.check_body(
            'ADD result.color, program.local[3], program.local[4];\n'
            'ADD result.texcoord[0], -vertex.color.zyxw, program.env[2].x;\n'
            'ADD result.texcoord[1], r0.wzyx, -r0;\n'
            'ADD result.texcoord[2], vertex.position, vertex.normal;\n'
            'ADD result.texcoord[3], {1, -2, 3.5, 4}, 0.25;')
        self.assertIn('ADD', opnames(b))

    def test_dp3(self):
        self.check_body('DP3 result.color, vertex.position, r1;\n'
                        'DP3 result.texcoord[0], -r0.wzyx, program.local[5];\n'
                        'DP3 r3.yw, r2, r2.zxyw;\n'
                        'MOV result.texcoord[1].yw, r3;')

    def test_dp4(self):
        self.check_body('DP4 result.color, vertex.position, r1;\n'
                        'DP4 result.texcoord[0], -r0.wzyx, program.local[5];\n'
                        'DP4 result.texcoord[1].xz, r0, r0;\n'
                        'DP4 result.texcoord[2], vertex.color, -vertex.normal;')

    def test_dph(self):
        self.check_body('DPH result.color, -program.local[3], '
                        'program.local[4];\n'
                        'DPH result.texcoord[0], vertex.normal, vertex.color;\n'
                        'DPH result.texcoord[1], r0.zzzz, '
                        '-vertex.position.wxyz;\n'
                        'DPH result.texcoord[2], -r1.wzyx, -r0;')

    def test_dst(self):
        self.check_body('DST result.color, program.local[3], '
                        'program.local[4];\n'
                        'DST result.texcoord[0], vertex.color.yyzz, '
                        '-vertex.texcoord[0].xyxy;\n'
                        'DST result.texcoord[1], -r0, r1.wzyx;')

    def test_ex2(self):
        self.check_body('EX2 result.color, r0.x;\n'
                        'EX2 result.texcoord[0].yz, -vertex.color.w;\n'
                        'EX2 result.texcoord[1], program.env[7].z;')

    def test_exp(self):
        self.check_body('EXP result.color, r0.y;\n'
                        'EXP result.texcoord[0], -vertex.texcoord[0].y;\n'
                        'EXP result.texcoord[1].xw, program.env[7].w;')

    def test_flr(self):
        self.check_body('FLR result.color, r0;\n'
                        'FLR result.texcoord[0], -program.local[1].yzwx;\n'
                        'FLR result.texcoord[1].xz, -vertex.texcoord[0].yyxx;')

    def test_frc(self):
        self.check_body('FRC result.color, r0;\n'
                        'FRC result.texcoord[0], -program.local[1].yzwx;\n'
                        'FRC result.texcoord[1].yw, vertex.texcoord[0].yyxx;')

    def test_lg2(self):
        self.check_body('LG2 result.color, r0.z;\n'
                        'LG2 result.texcoord[0].w, vertex.color.x;\n'
                        'LG2 result.texcoord[1], -program.env[3].y;',
                        min_ratio=0.2)

    def test_lit(self):
        self.check_body('LIT result.color, r0;\n'
                        'LIT result.texcoord[0], -program.local[1].wzyx;\n'
                        'LIT result.texcoord[1].yz, r2;')

    def test_log(self):
        self.check_body('LOG result.color, r0.w;\n'
                        'LOG result.texcoord[0], -vertex.position.z;\n'
                        'LOG result.texcoord[1].yz, vertex.texcoord[0].x;')

    def test_mad(self):
        b = self.check_body(
            'MAD result.color, program.local[3], program.local[4], '
            'program.local[5];\n'
            'MAD r3, r0, r1, r2;\n'
            'MOV result.texcoord[0], r3;\n'
            'MAD result.texcoord[1], r0, r0, r1;\n'
            'MAD result.texcoord[2], vertex.position, vertex.normal, '
            'vertex.color;\n'
            'MAD result.texcoord[3], -r0.wzyx, vertex.color, '
            'program.local[3].y;')
        self.assertIn('MAD_2', opnames(b))

    def test_max(self):
        self.check_body('MAX result.color, r0, r1;\n'
                        'MAX result.texcoord[0], -vertex.position, '
                        'program.local[3].x;\n'
                        'MAX result.texcoord[1], r0, -r0.yxwz;')

    def test_min(self):
        self.check_body('MIN result.color, r0, r1;\n'
                        'MIN result.texcoord[0], -vertex.position, '
                        'program.local[3].x;\n'
                        'MIN result.texcoord[1], r0, -r0.yxwz;')

    def test_mov(self):
        self.check_body('MOV result.color, -r0.wzyx;\n'
                        'MOV result.texcoord[0].zw, vertex.normal.zzwx;\n'
                        'MOV result.texcoord[1], program.local[9].y;\n'
                        'MOV result.texcoord[2].xy, vertex.texcoord[3];\n'
                        'MOV result.color.secondary, -{1, 2, 3, 4};')

    def test_mul(self):
        self.check_body('MUL result.color, r0, r1;\n'
                        'MUL result.texcoord[0], -vertex.color, '
                        'program.local[3].wwzz;\n'
                        'MUL result.texcoord[1], program.local[3], '
                        'program.env[3];\n'
                        'MUL result.texcoord[2], r2, -r2.x;')

    def test_pow(self):
        b = self.check_body(
            'POW result.color, program.local[3].x, program.local[4].y;\n'
            'POW result.texcoord[0], r0.x, r0.z;\n'
            'POW result.texcoord[1], -r0.y, r0.w;\n'
            'POW result.texcoord[2], r0.x, -r0.y;\n'
            'POW result.texcoord[3].xz, vertex.color.x, -program.local[3].z;\n'
            'POW result.texcoord[4], vertex.color.y, vertex.color.y;',
            min_ratio=0.2)
        self.assertIn('POW', opnames(b))

    def test_rcp(self):
        self.check_body('RCP result.color, r0.x;\n'
                        'RCP result.texcoord[0], -vertex.position.y;\n'
                        'RCP result.texcoord[1].w, program.local[3].w;')

    def test_rsq(self):
        self.check_body('RSQ result.color, r0.x;\n'
                        'RSQ result.texcoord[0], -vertex.position.y;\n'
                        'RSQ result.texcoord[1].w, -program.local[3].w;')

    def test_sge(self):
        self.check_body('SGE result.color, r0, r0.xxyy;\n'
                        'SGE result.texcoord[0], vertex.position, '
                        '-program.local[3];\n'
                        'SGE result.texcoord[1], -r0, r1.wzyx;')

    def test_slt(self):
        self.check_body('SLT result.color, r0, r0.xxyy;\n'
                        'SLT result.texcoord[0], vertex.position, '
                        '-program.local[3];\n'
                        'SLT result.texcoord[1], -r0, r1.wzyx;')

    def test_sub(self):
        self.check_body('SUB result.color, program.local[3], '
                        '-program.local[4].wwxy;\n'
                        'SUB result.texcoord[0], -vertex.color, '
                        'vertex.position;\n'
                        'SUB result.texcoord[1], r0, r0.yzwx;\n'
                        'SUB result.texcoord[2], -r1, -r2;')

    def test_swz(self):
        self.check_body('SWZ result.color, program.local[0], -x, 0, -1, w;\n'
                        'SWZ result.texcoord[0], vertex.normal, w, -w, z, -0;\n'
                        'SWZ result.texcoord[1], vertex.texcoord[0], '
                        '-y, x, 1, 0;\n'
                        'SWZ r3, {1, 2, 3, 4}, w, -z, +y, x;\n'
                        'MOV result.texcoord[2], r3;\n'
                        'SWZ result.texcoord[3].yw, r2, -1, -x, 0, +z;')

    def test_xpd(self):
        b = self.check_body(
            'XPD result.color.xyz, program.local[3], program.local[4];\n'
            'XPD result.texcoord[0].xyz, r0, r1;\n'
            'XPD r3.xyz, r0, r0.yzxw;\n'
            'MOV result.texcoord[1].xyz, r3;\n'
            'XPD result.texcoord[2].xyz, -vertex.normal, '
            'vertex.position.zyxw;\n'
            'XPD result.texcoord[3].xz, -r0.wzyx, -program.local[2];\n'
            'XPD result.texcoord[4], r1, r2;')
        self.assertIn('MAD_2', opnames(b))


# ===========================================================================
# The tricky cases
# ===========================================================================


class TestTricky(Base):

    def test_same_register_twice_no_copy(self):
        b = self.check(frame(
            'MUL result.color, program.local[3], program.local[3].wzyx;\n'
            'ADD result.texcoord[0], vertex.color, vertex.color.yyyy;\n'
            'MAD result.texcoord[1], program.local[3], r0, '
            'program.local[3].x;'))
        # the frame has 4 instructions; no scratch copies are needed
        self.assertEqual(b.ninstr, 4 + 3)

    def test_conflict_copies(self):
        # two parameters, two attributes, three parameters: 1 + 1 + 2 copies
        b = self.check(frame(
            'ADD result.color, program.local[3], program.local[4];\n'
            'ADD result.texcoord[0], vertex.position, vertex.color;\n'
            'MAD result.texcoord[1], program.local[3], program.local[4], '
            'program.local[5];'))
        self.assertEqual(b.ninstr, 4 + 2 + 2 + 3)

    def test_mad_2_only_for_three_temps(self):
        b = self.check(frame('MAD r3, r0, r1, r2;\n'
                             'MAD r3, r3, r1, r3;\n'
                             'MOV result.color, r3;'))
        self.assertEqual(opnames(b)[4:6], ['MAD_2', 'MAD'])

    def test_dp3_on_four_component_input(self):
        # w of the position (1) and of r1 must not count
        def setup(st, vx, i):
            st.env[1][3] = 7.0
        self.check(frame('DP3 result.color, vertex.position, r1;\n'
                         'DP3 result.texcoord[0], r1, r1;'), setup=setup)

    def test_swz_negation_zero_one(self):
        text = frame('SWZ result.color, r0, -0, -1, 0, 1;\n'
                     'SWZ result.texcoord[0], r0, -x, -y, -z, -w;')
        self.check(text)

    def test_normal_and_position_w_read_one(self):
        self.check(frame('MOV result.color, vertex.normal.wwww;\n'
                         'MOV result.texcoord[0], -vertex.position.wzyx;\n'
                         'DP4 result.texcoord[1], vertex.normal, r1;\n'
                         'RCP result.texcoord[2], vertex.normal.w;'))

    def test_lit_edge_cases(self):
        cases = [(0.0, 0.5, 9.0, 3.0),      # x = 0: no specular
                 (-1.0, 2.0, 0.0, 3.0),     # x < 0: y and z 0
                 (0.5, 0.0, 0.0, 0.0),      # 0^0 = 1
                 (0.5, -0.5, 0.0, 2.0),     # y < 0 -> 0
                 (1.0, 0.5, 0.0, 200.0),    # w clamped to < 128
                 (1.0, 2.0, 0.0, -200.0),   # w clamped to > -128
                 (2.0, 0.25, 0.0, 0.5),
                 (1.0, 1.0, 0.0, 127.5)]

        def setup(st, vx, i):
            st.local[0] = list(cases[i % len(cases)])
        self.check(frame('LIT result.color, r0;\n'
                         'LIT result.texcoord[0], program.local[0].xyzw;'),
                   n=len(cases) * 2, setup=setup)

    def test_pow_same_register_signs(self):
        def setup(st, vx, i):
            st.local[0] = [abs(st.local[0][0]) + 0.1, -abs(st.local[0][1]),
                           st.local[0][2], st.local[0][3]]
        self.check(frame('POW result.color, r0.x, -r0.y;\n'
                         'POW result.texcoord[0], -r0.y, r0.x;\n'
                         'POW result.texcoord[1], r0.x, r0.z;'), setup=setup)

    def test_flr_negated(self):
        self.check(frame('FLR result.color, -r0;\n'
                         'FLR result.texcoord[0], -vertex.texcoord[0].xyxy;'))

    def test_dph_negated(self):
        self.check(frame('DPH result.color, -r0, r1;\n'
                         'DPH result.texcoord[0], -vertex.normal, r1;'))

    def test_write_masks(self):
        body = ''
        for m in range(1, 16):
            mask = ''.join('xyzw'[c] for c in range(4) if m >> c & 1)
            unit = m % 6
            body += 'MOV r3, -r1;\n'
            body += 'MOV r3.%s, r0.wzyx;\n' % mask
            body += 'ADD result.texcoord[%d].%s, r3, r2;\n' % (unit, mask)
            body += 'MOV result.color, r3;\n'
        self.check(frame(body))

    def test_matrix_bindings(self):
        for name in ('modelview', 'projection', 'mvp', 'texture',
                     'texture[3]', 'texture[5]'):
            decl = ''
            body = ''
            for j, mod in enumerate(('', '.inverse', '.transpose',
                                     '.invtrans')):
                decl += 'PARAM m%d[] = { state.matrix.%s%s };\n' % (j, name,
                                                                   mod)
                for r in range(4):
                    body += ('DP4 result.texcoord[%d].%s, m%d[%d], '
                             'vertex.position;\n' % (j, 'xyzw'[r], j, r))
            b = self.check(frame(body, decl), n=16)
            self.assertEqual(b.nparams, 16 + 3)

    def test_matrix_row_ranges(self):
        self.check(frame('DP4 result.color.x, m[0], r1;\n'
                         'DP4 result.color.y, m[1], r1;\n'
                         'DP4 result.color.z, state.matrix.texture[2]'
                         '.invtrans.row[3], r1;\n'
                         'MOV result.color.w, m[1].w;',
                         'PARAM m[2] = { state.matrix.projection.transpose'
                         '.row[1..2] };\n'))

    def test_outputs(self):
        b = self.check(frame('MOV result.color.primary, r0;\n'
                             'MOV result.color.front.secondary, r1;\n'
                             'MOV result.fogcoord, r2.y;\n'
                             'MOV result.pointsize.x, r1.z;\n'
                             'MOV result.texcoord[5], r2;'))
        self.assertEqual(b.outputs,
                         H['RVP_OUT_POS'] | H['RVP_OUT_COLOR0'] |
                         H['RVP_OUT_COLOR1'] | H['RVP_OUT_FOGC'] |
                         H['RVP_OUT_PSIZE'] | H['RVP_OUT_TEX0'] << 5)

    def test_position_invariant(self):
        text = ('!!ARBvp1.0\nOPTION ARB_position_invariant;\n'
                'MOV result.color, vertex.color;\n'
                'MAD result.texcoord[0].xy, vertex.texcoord[0], 2.0, '
                'program.local[0];\nEND\n')
        b = self.check(text)
        self.assertEqual(b.pos_end, 3)
        self.assertEqual(opnames(b)[:4], ['DOT'] * 4)

    def test_dst_partial_masks(self):
        # the texcoord rule follows DST's real reads: z of src1 is unused
        self.check(frame('DST result.color.yw, r0, vertex.texcoord[0].xyzy;\n'
                         'DST result.texcoord[0].xz, vertex.texcoord[1].yxyy, '
                         'r1;'))

    def test_twelve_temporaries(self):
        names = ['t%d' % i for i in range(12)]
        body = ''.join('MOV %s, program.local[%d];\n' % (t, i)
                       for i, t in enumerate(names))
        body += ''.join('ADD t0, t0, %s;\n' % t for t in names[1:])
        text = ('!!ARBvp1.0\nTEMP %s;\n%sMOV result.position, '
                'vertex.position;\nMOV result.color, t0;\nEND\n'
                % (', '.join(names), body))
        self.check(text, n=8)

    def test_temporaries_with_scratch(self):
        def prog(nt, line):
            names = ['t%d' % i for i in range(nt)]
            body = ''.join('MOV %s, program.local[%d];\n' % (t, i)
                           for i, t in enumerate(names))
            return ('!!ARBvp1.0\nTEMP %s;\n%sMOV result.position, '
                    'vertex.position;\n%s\nMOV result.color, t0;\nEND\n'
                    % (', '.join(names), body, line))
        mad = 'MAD t0, program.local[20], program.local[21], program.local[22];'
        self.check(prog(10, mad), n=8)                    # 10 + 2 scratch
        self.assertError(prog(11, mad), 15, 'out of temporaries')
        self.check(prog(11, 'FLR t0, t1;'), n=8)          # 11 + 1 scratch
        self.assertError(prog(12, 'FLR t0, t1;'), 16, 'out of temporaries')

    def test_instruction_limit(self):
        def prog(n):
            return ('!!ARBvp1.0\nTEMP t;\nMOV t, vertex.position;\n' +
                    'ADD t, t, program.local[1];\n' * (n - 2) +
                    'MOV result.position, t;\nEND\n')
        # RVP v1 (the default): what minigl.library loads (audit vpc-5)
        b = Blob(vpc.compile_program(prog(64)).blob())
        self.assertEqual(b.ninstr, 64)
        self.assertEqual(H['RVP_V1_MAX_INST'], 64)
        # the 65th instruction is the last MOV, on line 3 + 63 + 1
        self.assertError(prog(65), 67, 'more than 64 hardware')
        # the hardware's banks, asked for
        b = Blob(vpc.compile_program(prog(128), large=True).blob())
        self.assertEqual(b.ninstr, 128)
        # the 129th instruction is the last MOV, on line 3 + 127 + 1
        self.assertError(prog(129), 131, 'more than 128 hardware',
                         large=True)

    def test_relative_addressing(self):
        # the palette program: three rows a part, the part from the vertex;
        # entries shared with other operands; two reads of different
        # vectors in one instruction; relative and direct at one index
        text = ('!!ARBvp1.0\nADDRESS a;\nTEMP t, n;\n'
                'PARAM k = program.local[7];\n'
                'PARAM m[] = { program.local[0..11], program.local[7], '
                '{1, 2, 3, 4}, program.env[5] };\n'
                'PARAM q[2] = { program.env[0..1] };\n'
                'ADD t, vertex.texcoord[2].x, 0.5;\n'
                'ARL a.x, t.x;\n'
                'DP4 result.position.x, m[a.x], vertex.position;\n'
                'DP4 result.position.y, m[a.x + 1], vertex.position;\n'
                'DP4 result.position.z, m[a.x+2], vertex.position;\n'
                'MOV result.position.w, {0, 0, 0, 1};\n'
                'MAD result.color, m[a.x], m[a.x + 1], m[0];\n'
                'MOV result.texcoord[0], -m[a.x + 3].wzyx;\n'
                'ARL a.x, -t.x;\n'
                'ADD result.texcoord[1], m[a.x + 14], k;\n'
                'ADD result.texcoord[2], q[1], {1, 2, 3, 4};\nEND\n')

        def setup(st, vx, i):
            vx.texcoord[2][0] = float(i % 12)
        b = self.check(text, n=48, setup=setup, min_ratio=0.9)
        # the array first and whole, its double included; the constant and
        # local 7 are not bound again; env 1 is (of q only what is used)
        self.assertEqual([x[2] for x in b.bindings[:13]],
                         list(range(12)) + [7])
        self.assertEqual(b.nparams, 15 + 3)

    def test_relative_negative(self):
        # ARL rounds down, not towards zero
        text = ('!!ARBvp1.0\nADDRESS a;\n'
                'PARAM m[] = { program.local[0..7] };\n'
                'MOV result.position, vertex.position;\n'
                'ARL a.x, vertex.texcoord[0].x;\n'
                'MOV result.color, m[a.x + 4];\nEND\n')
        self.check(text, n=64, min_ratio=0.9)

    def test_parameter_limit(self):
        def prog(n):
            # n distinct literals: one parameter vector and one hardware
            # instruction each (a second parameter source costs a copy)
            return ('!!ARBvp1.0\nTEMP t;\nMOV t, vertex.position;\n' +
                    ''.join('ADD t, t, {%d.0, 0, 0, 0};\n' % (i + 1)
                            for i in range(n)) +
                    'MOV result.position, t;\nEND\n')
        self.assertEqual(H['RVP_V1_MAX_PARAM'], 96)
        b = Blob(vpc.compile_program(prog(62)).blob())
        self.assertEqual((b.ninstr, b.nparams), (64, 62))
        # in v1 the 64 instructions run out before the 96 parameters
        self.assertError(prog(63), 3 + 63 + 1, 'more than 64 hardware')
        b = Blob(vpc.compile_program(prog(97), large=True).blob())
        self.assertEqual(b.nparams, 97)

    def test_large(self):
        # 128 instructions, 63 of them with a row of its own from both ends
        # of local and env: all of them in the result
        text = ('!!ARBvp1.0\nTEMP t;\nMOV t, vertex.position;\n' +
                ''.join('MUL t, t, vertex.normal;\n'
                        'ADD t, t, program.%s[%d];\n'
                        % (('local', 191 - k) if k & 1 else ('env', 95 + k))
                        for k in range(63)) +
                'MOV result.position, t;\nEND\n')
        b = self.check(text, n=16, min_ratio=0.9, large=True)
        self.assertEqual((b.ninstr, b.nparams), (128, 63))
        self.assertError(text, 7, 'program.local[190]: v1 has 96 (0..95) '
                         '(--large: 192')
        with self.assertRaises(vpc.CompileError) as cm:
            vpc.compile_program(re.sub(r'\[\d+\]', '[0]', text))
        self.assertIn('more than 64 hardware instructions (--large: 128',
                      cm.exception.msg)
        # 192 rows, one read by the vertex's own number
        text = ('!!ARBvp1.0\nADDRESS a;\n'
                'PARAM m[192] = { program.local[0..191] };\n'
                'MOV result.position, vertex.position;\n'
                'ARL a.x, vertex.normal.x;\n'
                'MOV result.color, m[a.x];\n'
                'MOV result.color.secondary, m[191];\nEND\n')

        def setup(st, vx, i):
            vx.normal[0] = float(i)
        b = self.check(text, n=192, setup=setup, min_ratio=0.9, large=True)
        self.assertEqual(b.nparams, 192)
        self.assertError(text, 3, 'v1 has 96')
        self.assertError(text.replace('192', '193').replace('191', '192'), 3,
                         'v1 has 192 (0..191)', large=True)
        text = ('!!ARBvp1.0\nTEMP t;\nMOV t, vertex.position;\n' +
                ''.join('ADD t, t, {%d.0, 0, 0, 0};\n' % k
                        for k in range(1, 97)) +
                'MOV result.position, t;\nEND\n')
        b = self.check(text, n=4, large=True)
        self.assertEqual((b.ninstr, b.nparams), (98, 96))
        text = ('!!ARBvp1.0\nPARAM m[] = { program.local[0..95], '
                'program.env[0..96] };\nADDRESS a;\n'
                'MOV result.position, vertex.position;\nARL a.x, '
                'vertex.normal.x;\nMOV result.color, m[a.x];\nEND\n')
        with self.assertRaises(vpc.CompileError) as cm:
            vpc.compile_program(text, large=True)
        self.assertIn('more than 192 parameter vectors', cm.exception.msg)
        self.assertNotIn('--large', cm.exception.msg)

    def test_large_leaves_the_small_alone(self):
        # a program that fits comes out the same, asked for or not
        some = 0
        for name in sorted(os.listdir(SHADER_DIR)):
            with open(os.path.join(SHADER_DIR, name), 'rb') as f:
                text = f.read()
            try:
                small = vpc.compile_program(text).blob()
            except vpc.CompileError:
                self.assertIn('large', name)    # a worked example of one
                continue
            self.assertEqual(vpc.compile_program(text, large=True).blob(),
                             small, name)
            some += 1
        self.assertGreater(some, 8)


# ===========================================================================
# Closed forms: the parser's semantics and the example programs, checked
# against values computed here (independent of the IR)
# ===========================================================================


def pvs_outputs(text, vx, st, hw=False):
    return PvsMachine(vpc.compile_program(text).blob()).run(vx, st, hw)


class TestSemantics(Base):

    def expect(self, text, want, n=16, tol=1e-9):
        """want(vx, st) -> {output key: [4 values or None]}"""
        rng = random.Random(7)
        prog = vpc.parse(text)
        for i in range(n):
            st = GLState(rng)
            vx = Vertex(rng)
            exp = want(vx, st)
            got_ref = ArbReference(prog).run(vx, st)
            got_pvs = pvs_outputs(text, vx, st)
            for key, vals in exp.items():
                for c, v in enumerate(vals):
                    if v is None:
                        continue
                    self.assertAlmostEqual(got_ref[key][c], v, delta=tol *
                                           max(1, abs(v)), msg='ref %r' % (key,))
                    pk = output_key_to_pvs(key)
                    self.assertAlmostEqual(got_pvs[pk][c], v, delta=tol *
                                           max(1, abs(v)), msg='pvs %r' % (key,))

    def test_constants_arrays_aliases(self):
        text = ('!!ARBvp1.0\n'
                'PARAM c = {1, 2};\n'
                'PARAM s = -3.5;\n'
                'PARAM arr[] = { {4, 5, 6, 7}, program.local[2..3], 0.5 };\n'
                'OUTPUT oc = result.color;\n'
                'ALIAS col = oc;\n'
                'TEMP t;\n'
                'ALIAS u = t;\n'
                'MOV result.position, vertex.position;\n'
                'MOV col, c;\n'
                'MOV result.texcoord[0], s;\n'
                'MOV u, arr[2];\n'
                'MOV result.texcoord[1], t;\n'
                'MOV result.texcoord[2], arr[0].wzyx;\n'
                'MOV result.texcoord[3], -arr[3];\n'
                'MOV result.texcoord[4], {1, 2, 3}.z;\n'
                'MUL result.texcoord[5], 2, vertex.texcoord[0].y;\n'
                'END\n')

        def want(vx, st):
            return {('color', 0): [1, 2, 0, 1],
                    ('texcoord', 0): [-3.5] * 4,
                    ('texcoord', 1): st.local[3],
                    ('texcoord', 2): [7, 6, 5, 4],
                    ('texcoord', 3): [-0.5] * 4,
                    ('texcoord', 4): [3] * 4,
                    ('texcoord', 5): [2 * vx.texcoord[0][1]] * 4}
        self.expect(text, want)

    def test_swizzle_mask_negate(self):
        text = ('!!ARBvp1.0\nTEMP a;\n'
                'MOV result.position, vertex.position;\n'
                'MOV a, -program.env[4].yzwx;\n'
                'MOV a.yw, program.local[1].x;\n'
                'MOV result.color, a;\n'
                'SWZ result.texcoord[0], program.env[5], 1, -w, 0, -x;\n'
                'END\n')

        def want(vx, st):
            e = st.env[4]
            ln = st.local[1]
            e5 = st.env[5]
            return {('color', 0): [-e[1], ln[0], -e[3], ln[0]],
                    ('texcoord', 0): [1, -e5[3], 0, -e5[0]]}
        self.expect(text, want)

    def test_matrix_semantics(self):
        text = ('!!ARBvp1.0\n'
                'PARAM mv[] = { state.matrix.modelview };\n'
                'PARAM pt[] = { state.matrix.projection.transpose };\n'
                'MOV result.position, vertex.position;\n'
                'MOV result.color, mv[1];\n'
                'MOV result.texcoord[0], pt[2];\n'
                'MOV result.texcoord[1], state.matrix.mvp.row[3];\n'
                'MOV result.texcoord[2], state.matrix.texture[4].inverse'
                '.row[0];\n'
                'MOV result.texcoord[3], state.matrix.modelview[0].invtrans'
                '.row[2];\n'
                'END\n')

        def want(vx, st):
            mvp = mat_mul(st.projection, st.modelview)
            ti = mat_inverse(st.texture[4])
            mi = mat_inverse(st.modelview)
            return {('color', 0): st.modelview[1],
                    ('texcoord', 0): [st.projection[r][2] for r in range(4)],
                    ('texcoord', 1): mvp[3],
                    ('texcoord', 2): ti[0],
                    ('texcoord', 3): [mi[c][2] for c in range(4)]}
        self.expect(text, want, tol=1e-6)


def _read_example(name):
    with open(os.path.join(SHADER_DIR, name), 'rb') as f:
        return f.read()


class TestExamples(Base):

    def example(self, name):
        text = _read_example(name)
        b = self.check(text, n=64)
        self.assertLessEqual(b.ninstr, H['R2PVS_MAX_INST'])
        self.assertLessEqual(b.nparams, H['R2PVS_MAX_PARAM'])
        self.assertEqual(b.text, text)
        return text, b

    def closed_form(self, text, want, hw_tol=TOL_HW_APPROX):
        rng = random.Random(11)
        for i in range(32):
            st = GLState(rng)
            vx = Vertex(rng)
            exp = want(vx, st)
            for hw, tol in ((False, 1e-9), (True, hw_tol)):
                got = pvs_outputs(text, vx, st, hw)
                for key, vals in exp.items():
                    for c, v in enumerate(vals):
                        g = got[output_key_to_pvs(key)][c]
                        self.assertLessEqual(abs(g - v), tol * max(1, abs(v)),
                                             '%s %r.%s: %r vs %r' % (
                                                 'hw' if hw else 'exact',
                                                 key, 'xyzw'[c], g, v))

    def test_transform(self):
        text, b = self.example('transform.vp')
        self.assertEqual((b.ninstr, b.nparams), (6, 4))

        def want(vx, st):
            mvp = mat_mul(st.projection, st.modelview)
            return {('position',): mat_vec(mvp, vx.position + [1.0]),
                    ('color', 0): vx.color,
                    ('texcoord', 0): vx.texcoord[0] + [0.0, 1.0]}
        self.closed_form(text, want, TOL_HW_PLAIN)

    def test_light1(self):
        text, b = self.example('light1.vp')
        self.assertEqual((b.ninstr, b.nparams), (15, 10))

        def want(vx, st):
            mvp = mat_mul(st.projection, st.modelview)
            it = mat_transpose(mat_inverse(st.modelview))
            n = [sum(it[r][k] * vx.normal[k] for k in range(3))
                 for r in range(3)]
            ln = math.sqrt(sum(x * x for x in n))
            n = [x / ln for x in n]
            ldir = st.local[0]
            col = st.local[1]
            d = max(sum(n[k] * ldir[k] for k in range(3)), 0.0)
            return {('position',): mat_vec(mvp, vx.position + [1.0]),
                    ('color', 0): [col[0] * d, col[1] * d, col[2] * d,
                                   col[3]],
                    ('texcoord', 0): vx.texcoord[0] + [0.0, 1.0]}
        self.closed_form(text, want, 2.0 ** -11)

    def test_keyblend(self):
        text, b = self.example('keyblend.vp')
        self.assertEqual((b.ninstr, b.nparams), (14, 7))
        self.assertEqual(b.inputs, H['RVP_IN_POS'] | H['RVP_IN_NORMAL'] |
                         H['RVP_IN_COLOR0'] | H['RVP_IN_TEX0'])

        def want(vx, st):
            t = st.local[0][0]
            scale, ambient = st.local[1][0], st.local[1][1]
            a, bb = vx.position, vx.normal
            p = [a[k] + t * (bb[k] - a[k]) for k in range(3)] + [1.0]
            mvp = mat_mul(st.projection, st.modelview)
            sa, sb = vx.color[0], vx.color[1]
            s = (sa + t * (sb - sa)) * scale + ambient
            s = min(max(s, 0.0), 1.0)
            return {('position',): mat_vec(mvp, p),
                    ('color', 0): [s, s, s, 1.0],
                    ('texcoord', 0): vx.texcoord[0] + [0.0, 1.0]}
        self.closed_form(text, want, TOL_HW_PLAIN)

    def test_palette(self):
        # every part a byte alpha can name, 3 * part / 255 as GL makes it
        text = _read_example('palette.vp')

        def setup(st, vx, i):
            vx.color[3] = f32(3 * (i % 28) / 255.0)
        self.check(text, n=56, setup=setup, min_ratio=0.9)
        rng = random.Random(3)
        for part in range(28):
            st = GLState(rng)
            vx = Vertex(rng)
            vx.color[3] = f32(3 * part / 255.0)
            p = vx.position + [1.0]
            q = [sum(a * b for a, b in zip(st.local[3 * part + r], p))
                 for r in range(3)] + [1.0]
            want = mat_vec(st.base('mvp', 0), q)
            got = pvs_outputs(text, vx, st)[(OUT_POS, 0)]
            for c in range(4):
                self.assertLessEqual(abs(got[c] - want[c]),
                                     1e-6 * max(1, abs(want[c])))

    def test_largerows(self):
        # each vertex its own row of 187, moved by .xy, .zw to red and green
        text = _read_example('largerows.vp')

        def setup(st, vx, i):
            vx.color[3] = (i % 187) / 255.0
        b = self.check(text, n=187, setup=setup, large=True)
        self.assertEqual((b.ninstr, b.nparams), (11, 192))
        with self.assertRaises(vpc.CompileError):
            vpc.compile_program(text)

    def test_sizes_report(self):
        rows = []
        for name in sorted(os.listdir(SHADER_DIR)):
            if name.endswith('.vp'):
                c = vpc.compile_program(_read_example(name),
                                        large=name.startswith('large'))
                rows.append('%s: %d instructions, %d parameters, %d '
                            'temporaries, %d bytes'
                            % (name, len(c.code), c.nparams, c.ntemps,
                               len(c.blob())))
        # transform, light1, keyblend; cel and outline (GLCel, 2026-12-04);
        # long (GLBench's, for test_vprog test_toggle64, 2026-12-05);
        # outlinefog (Archipel's cel renderer, 2026-12-04); palette (ARL,
        # 2026-12-23); sprite (GLSprite, a size of each point's own,
        # 2026-12-26); largerows (a large program, 2026-12-27)
        self.assertEqual(len(rows), 10)
        if '-v' in sys.argv:
            sys.stderr.write('\n' + '\n'.join(rows) + '\n')


# ===========================================================================
# Encoding details: Mesa's bits for a few instructions, worked out by hand
# from MAKE_VSF_OP/MAKE_VSF_SOURCE
# ===========================================================================


class TestGolden(unittest.TestCase):

    def code(self, body):
        return vpc.compile_program('!!ARBvp1.0\n' + body + '\nEND\n').code

    def test_dp4_position(self):
        c = self.code('DP4 result.position.x, state.matrix.mvp.row[0], '
                      'vertex.position;')
        # op DOT | class POS | write X; param 0 .xyzw; attr 0 .xyz1 (v1 w);
        # unused = attr source with class NONE
        self.assertEqual(c[0], [0x00100401, 0x00d10002, 0x01510001,
                                0x01510009])

    def test_mov_is_add_with_zero(self):
        c = self.code('TEMP t;\nMOV t.yw, -program.local[0].wzyx;\n'
                      'DP4 result.position, t, vertex.position;')
        # ADD temp0 .yw: 3 | 0 | (0xa << 20)
        # src0: param 0, sel w z y x, neg all: 3<<13|2<<16|1<<19|0<<22|15<<25|2
        s0 = 3 << 13 | 2 << 16 | 1 << 19 | 15 << 25 | 2
        s1 = (s0 & ~(0xfff << 13)) | 0x924 << 13
        self.assertEqual(c[0], [0x00a00003, s0, s1, (s1 & ~15) | 9])

    def test_mad_2_and_scratch_numbering(self):
        c = self.code('TEMP a, b, d;\nMOV a, vertex.position;\n'
                      'MOV b, a;\nMOV d, b;\n'
                      'MAD a, a, b, d;\n'
                      'ADD d, program.local[0], program.local[1];\n'
                      'MOV result.position, a;')
        self.assertEqual(c[3][0] & 0xff, vpc.R2PVS_OP_MAD_2)
        # the scratch copy goes to temporary 11
        self.assertEqual(c[4][0], 0x00f00003 | 11 << 13)
        self.assertEqual(c[5][1] & 0x1fff, 11 << 5 | 0)

    def test_pow_layout(self):
        c = self.code('TEMP t;\nMOV t, vertex.position;\n'
                      'POW result.position, t.y, -t.w;')
        # one POW: base y in x, exponent w in z (negated), ZERO in y and w
        s0 = 1 << 13 | 4 << 16 | 3 << 19 | 4 << 22 | 4 << 25
        self.assertEqual(c[1][0] & 0xff, vpc.R2PVS_OP_POW)
        self.assertEqual(c[1][1], s0)


# ===========================================================================
# The RVP blob
# ===========================================================================


class TestBlob(unittest.TestCase):

    def test_header_fields(self):
        text = _read_example('transform.vp')
        data = vpc.compile_program(text).blob()
        self.assertEqual(data[:4], b'RVP1')                 # big-endian magic
        self.assertEqual(data[4:8], b'\x00\x01\x00\x28')
        b = Blob(data)
        self.assertEqual(b.ninstr, 6)
        self.assertEqual(b.nparams, 4)
        self.assertEqual(b.pos_end, 3)
        self.assertEqual(b.nbind, 4)
        self.assertEqual(b.nconst, 0)
        self.assertEqual(b.inputs, H['RVP_IN_POS'] | H['RVP_IN_COLOR0'] |
                         H['RVP_IN_TEX0'])
        self.assertEqual(b.outputs, H['RVP_OUT_POS'] | H['RVP_OUT_COLOR0'] |
                         H['RVP_OUT_TEX0'])
        self.assertEqual(b.text_len, len(text))
        self.assertEqual(b.text, text)
        self.assertEqual(b.bindings, [(r, H['RVP_BIND_MATRIX'],
                                       H['RVP_MTX_MVP'], r)
                                      for r in range(4)])
        # the first instruction, big-endian, right after the header
        self.assertEqual(data[40:44], b'\x00\x10\x04\x01')

    def test_layout_and_padding(self):
        base = ('!!ARBvp1.0\nPARAM k = {0.5, -2, 8, 1};\n'
                'MAD result.position, vertex.position, k, 0.25;\nEND\n')
        for extra in range(4):
            text = (base + ' ' * extra).encode('ascii')
            data = vpc.compile_program(text).blob()
            self.assertEqual(len(data) % 4, 0)
            b = Blob(data)
            self.assertEqual(b.text, text)
            self.assertEqual(b.text_offset, 40 + 16 * b.ninstr + 8 * b.nbind +
                             16 * b.nconst)
            self.assertEqual(b.nconst, 2)
            self.assertEqual(b.consts, [(0.5, -2.0, 8.0, 1.0),
                                        (0.25, 0.25, 0.25, 0.25)])
            kinds = [k for _, k, _, _ in b.bindings]
            self.assertEqual(kinds.count(H['RVP_BIND_CONST']), 2)
            # constants as big-endian IEEE singles
            off = 40 + 16 * b.ninstr + 8 * b.nbind
            self.assertEqual(data[off:off + 4], struct.pack('>f', 0.5))

    def test_text_round_trip_crlf(self):
        text = b'!!ARBvp1.0\r\n# comment\r\nMOV result.position, ' \
               b'vertex.position;\r\nEND\r\n'
        b = Blob(vpc.compile_program(text).blob())
        self.assertEqual(b.text, text)

    def test_constants_shared(self):
        text = ('!!ARBvp1.0\nTEMP t;\nMOV t, vertex.position;\n'
                'MUL t, t, 0.5;\nADD t, t, {0.5, 0.5, 0.5, 0.5};\n'
                'MAD t, t, 0.5, program.local[0];\n'
                'MOV result.position, t;\nEND\n')
        b = Blob(vpc.compile_program(text).blob())
        self.assertEqual(b.nconst, 1)
        self.assertEqual(b.nparams, 2)
        self.assertEqual(b.nbind, 2)

    def test_unused_param_not_bound(self):
        text = ('!!ARBvp1.0\nPARAM a = program.local[7];\n'
                'PARAM b = program.env[3];\n'
                'MUL result.position, vertex.position, b;\nEND\n')
        b = Blob(vpc.compile_program(text).blob())
        self.assertEqual(b.bindings, [(0, H['RVP_BIND_ENV'], 3, 0)])
        self.assertEqual(b.nparams, 1)

    def test_matrix_binding_codes(self):
        text = ('!!ARBvp1.0\nTEMP t;\n'
                'DP4 t.x, state.matrix.texture[5].invtrans.row[2], '
                'vertex.position;\n'
                'DP4 t.y, state.matrix.projection.inverse.row[1], '
                'vertex.position;\n'
                'DP4 t.z, state.matrix.modelview.transpose.row[3], '
                'vertex.position;\n'
                'MOV result.position, t;\nEND\n')
        b = Blob(vpc.compile_program(text).blob())
        M = H['RVP_BIND_MATRIX']
        self.assertEqual(b.bindings, [
            (0, M, H['RVP_MTX_TEXTURE0'] + 5,
             2 | H['RVP_MTXF_INVERSE'] | H['RVP_MTXF_TRANSPOSE']),
            (1, M, H['RVP_MTX_PROJECTION'], 1 | H['RVP_MTXF_INVERSE']),
            (2, M, H['RVP_MTX_MODELVIEW'], 3 | H['RVP_MTXF_TRANSPOSE'])])


# ===========================================================================
# The command line and the C array
# ===========================================================================


def run_cli(*args):
    return subprocess.run([sys.executable, '-I', VPCOMPILE] + list(args),
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          universal_newlines=True)


class TestCommandLine(unittest.TestCase):

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix='vpcompile-test-')

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def path(self, name):
        return os.path.join(self.tmp, name)

    def test_blob_file(self):
        src = os.path.join(SHADER_DIR, 'keyblend.vp')
        r = run_cli(src, '-o', self.path('k.rvp'))
        self.assertEqual(r.returncode, 0, r.stderr)
        with open(self.path('k.rvp'), 'rb') as f:
            data = f.read()
        self.assertEqual(data, vpc.compile_program(_read_example(
            'keyblend.vp')).blob())

    def test_large_option(self):
        src = os.path.join(SHADER_DIR, 'largerows.vp')
        want = vpc.compile_program(_read_example('largerows.vp'),
                                   large=True).blob()
        for opt in ('--large', '--full-banks'):         # the older name too
            r = run_cli(src, '-o', self.path('l.rvp'), opt)
            self.assertEqual(r.returncode, 0, r.stderr)
            with open(self.path('l.rvp'), 'rb') as f:
                self.assertEqual(f.read(), want)
        r = run_cli(src, '-o', self.path('n.rvp'))
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('--large', r.stderr)
        self.assertFalse(os.path.exists(self.path('n.rvp')))

    def test_error_message(self):
        with open(self.path('bad.vp'), 'w') as f:
            f.write('!!ARBvp1.0\nTEMP t;\n\nMOV t, vertex.fogcoord;\nEND\n')
        r = run_cli(self.path('bad.vp'), '-o', self.path('bad.rvp'))
        self.assertEqual(r.returncode, 1)
        self.assertIn('bad.vp:4: error: v1: vertex.fogcoord', r.stderr)
        self.assertFalse(os.path.exists(self.path('bad.rvp')))

    def test_c_array(self):
        src = os.path.join(SHADER_DIR, 'light1.vp')
        r = run_cli(src, '-o', self.path('light1.h'), '--c-array',
                    'vp_light1')
        self.assertEqual(r.returncode, 0, r.stderr)
        with open(self.path('light1.h')) as f:
            h = f.read()
        self.assertIn('static const unsigned char vp_light1[] = {', h)
        self.assertNotIn('//', h)
        body = h[h.index('{') + 1:h.index('};')]
        data = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-f]{2})', body))
        self.assertEqual(data, vpc.compile_program(_read_example(
            'light1.vp')).blob())
        self.assertTrue(all(len(line) <= 79 for line in h.splitlines()))

    @unittest.skipUnless(shutil.which('cc'), 'no host C compiler')
    def test_c_array_compiles_as_c89(self):
        src = os.path.join(SHADER_DIR, 'keyblend.vp')
        r = run_cli(src, '-o', self.path('kb.h'), '--c-array', 'vp_keyblend')
        self.assertEqual(r.returncode, 0, r.stderr)
        with open(self.path('main.c'), 'w') as f:
            f.write('#include <stdio.h>\n#include "r2pvs.h"\n'
                    '#include "kb.h"\n'
                    'int main(void)\n{\n'
                    '    printf("%lx %lu %lu\\n", '
                    'RVP_GET32(vp_keyblend, 0), '
                    'RVP_HI(RVP_GET32(vp_keyblend, 2)), '
                    '(unsigned long) sizeof vp_keyblend);\n'
                    '    return 0;\n}\n')
        cc = subprocess.run(['cc', '-std=c89', '-pedantic', '-Wall', '-Werror',
                             '-I', os.path.dirname(HEADER_PATH), '-I',
                             self.tmp, self.path('main.c'), '-o',
                             self.path('main')],
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            universal_newlines=True)
        self.assertEqual(cc.returncode, 0, cc.stderr)
        out = subprocess.run([self.path('main')], stdout=subprocess.PIPE,
                             universal_newlines=True).stdout.split()
        size = len(vpc.compile_program(_read_example('keyblend.vp')).blob())
        self.assertEqual(out, ['52565031', '14', str(size)])

    def test_disasm(self):
        r = run_cli(os.path.join(SHADER_DIR, 'transform.vp'), '-o',
                    self.path('t.rvp'), '--disasm')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('state.matrix.mvp.row[3]', r.stdout)
        self.assertIn('DOT', r.stdout)

    def test_bad_c_name(self):
        r = run_cli(os.path.join(SHADER_DIR, 'transform.vp'), '-o',
                    self.path('t.h'), '--c-array', '9lives')
        self.assertNotEqual(r.returncode, 0)


# ===========================================================================
# What v1 refuses, with line numbers
# ===========================================================================

OK_TAIL = 'MOV result.position, vertex.position;\nEND\n'


class TestErrors(Base):

    def test_header(self):
        self.assertError(' !!ARBvp1.0\n' + OK_TAIL, 1, 'must begin with')
        self.assertError('!!ARBfp1.0\n' + OK_TAIL, 1, 'must begin with')

    def test_missing_end(self):
        self.assertError('!!ARBvp1.0\nMOV result.position, vertex.position;\n',
                         2, 'missing END')

    def test_arl_and_address(self):
        self.assertError('!!ARBvp1.0\n\nADDRESS a0, a1;\n' + OK_TAIL, 3,
                         'one address register')
        self.assertError('!!ARBvp1.0\nARL a0.x, vertex.position.x;\n' +
                         OK_TAIL, 2, 'not declared')
        arr = 'PARAM p[] = { program.local[0..3] };\nTEMP t;\n'
        for body, frag in (
                ('ARL a.y, vertex.position.x;', 'only .x'),
                ('ARL t.x, vertex.position.x;', 'ARL writes an address'),
                ('MOV a.x, vertex.position;', 'ARL writes an address'),
                ('MOV t, p[a.x];', 'before any ARL'),
                ('ARL a.x, vertex.position;', 'component suffix'),
                ('ARL a.x, vertex.position.x; MOV t, p[a.y];', 'only .x'),
                ('ARL a.x, vertex.position.x; MOV t, p[a.x + 64];', '-64..63'),
                ('ARL a.x, vertex.position.x; MOV t, p[a.x - 1];',
                 'leads outside'),
                ('ARL a.x, vertex.position.x; MOV t, a;', 'cannot be read')):
            self.assertError('!!ARBvp1.0\nADDRESS a;\n' + arr + body + '\n' +
                             OK_TAIL, 5, frag)
        self.assertError('!!ARBvp1.0\nPARAM p[] = { program.local[0..3] };\n'
                         'TEMP t;\nMOV t, p[t.x];\n' + OK_TAIL, 4,
                         'needs an ADDRESS')

    def test_inputs_refused(self):
        for item, frag in (('vertex.color.secondary', 'secondary'),
                           ('vertex.fogcoord', 'fogcoord'),
                           ('vertex.attrib[3]', 'generic attributes'),
                           ('vertex.weight', 'vertex blending'),
                           ('vertex.texcoord[6]', 'the R200 has 6')):
            self.assertError('!!ARBvp1.0\nTEMP t;\nMOV t, %s;\n' % item +
                             OK_TAIL, 3, frag)

    def test_texcoord_zw(self):
        self.assertError('!!ARBvp1.0\nMOV result.texcoord[0], '
                         'vertex.texcoord[0];\n' + OK_TAIL, 2,
                         'only 2 texture coordinate components')
        self.assertError('!!ARBvp1.0\nATTRIB tc = vertex.texcoord[2];\n'
                         'TEMP t;\n\nDP3 t, tc.xyxy, tc;\n' + OK_TAIL, 5,
                         'vertex.texcoord[2].z')
        self.assertError('!!ARBvp1.0\nTEMP t;\nRCP t, vertex.texcoord[1].w;\n'
                         + OK_TAIL, 3, 'only 2 texture')
        self.assertError('!!ARBvp1.0\nTEMP t;\n'
                         'SWZ t, vertex.texcoord[0], x, y, z, 1;\n' + OK_TAIL,
                         3, 'only 2 texture')
        self.assertError('!!ARBvp1.0\nTEMP t;\n'
                         'XPD t.y, vertex.texcoord[0], program.local[0];\n'
                         + OK_TAIL, 3, 'only 2 texture')
        # XPD's x reads only y and z of each source: .xyxy gives y and x
        vpc.compile_program('!!ARBvp1.0\nTEMP t;\n'
                            'XPD t.x, vertex.texcoord[0].xyxy, '
                            'program.local[0];\n' + OK_TAIL)

    def test_state_refused(self):
        self.assertError('!!ARBvp1.0\nPARAM l = state.light[0].diffuse;\n' +
                         OK_TAIL, 2, 'state.light is not supported')
        self.assertError('!!ARBvp1.0\nPARAM m[] = { state.matrix.palette[1] '
                         '};\n' + OK_TAIL, 2, 'palette')
        self.assertError('!!ARBvp1.0\nPARAM m = state.matrix.modelview[1]'
                         '.row[0];\n' + OK_TAIL, 2, 'only modelview matrix 0')
        self.assertError('!!ARBvp1.0\nPARAM m = state.matrix.mvp;\n' +
                         OK_TAIL, 2, 'needs a PARAM array')
        self.assertError('!!ARBvp1.0\nPARAM m = program.local[96];\n' +
                         OK_TAIL, 2, 'v1 has 96 (0..95) (--large: 192')

    def test_outputs(self):
        self.assertError('!!ARBvp1.0\nMOV result.color.back, '
                         'vertex.color;\n' + OK_TAIL, 2, 'back-facing')
        self.assertError('!!ARBvp1.0\nTEMP t;\nMOV t, vertex.position;\nEND\n',
                         0, 'never writes result.position')
        self.assertError('!!ARBvp1.0\nMOV result.position, '
                         'program.local[0];\nEND\n', 0,
                         'never reads vertex.position')
        self.assertError('!!ARBvp1.0\nOPTION ARB_position_invariant;\n' +
                         OK_TAIL, 3, 'ARB_position_invariant')

    def test_options(self):
        self.assertError('!!ARBvp1.0\nOPTION NV_vertex_program2;\n' + OK_TAIL,
                         2, 'not supported')
        self.assertError('!!ARBvp1.0\nTEMP t;\nOPTION ARB_position_invariant;'
                         '\n' + OK_TAIL, 3, 'before all other')

    def test_names(self):
        self.assertError('!!ARBvp1.0\nTEMP t;\nTEMP t;\n' + OK_TAIL, 3,
                         'already declared (line 2)')
        self.assertError('!!ARBvp1.0\nTEMP MOV;\n' + OK_TAIL, 2,
                         'reserved word')
        self.assertError('!!ARBvp1.0\nMOV q, vertex.position;\n' + OK_TAIL, 2,
                         "'q' is not declared")
        self.assertError('!!ARBvp1.0\nATTRIB a = vertex.color;\n'
                         'MOV a, vertex.position;\n' + OK_TAIL, 3,
                         'cannot be written')
        self.assertError('!!ARBvp1.0\nOUTPUT o = result.color;\nTEMP t;\n'
                         'MOV t, o;\n' + OK_TAIL, 4, 'cannot be read')

    def test_syntax(self):
        self.assertError('!!ARBvp1.0\nFOO result.position, vertex.position;\n'
                         'END\n', 2, 'unknown instruction')
        self.assertError('!!ARBvp1.0\nTEMP t;\nRCP t, vertex.position;\n' +
                         OK_TAIL, 3, 'component suffix')
        self.assertError('!!ARBvp1.0\nTEMP t;\nMOV t, vertex.position.xy;\n' +
                         OK_TAIL, 3, 'bad swizzle')
        self.assertError('!!ARBvp1.0\nTEMP t;\nMOV t.yx, vertex.position;\n' +
                         OK_TAIL, 3, 'bad write mask')
        self.assertError('!!ARBvp1.0\nTEMP t;\nMOV t, vertex.position\n' +
                         OK_TAIL, 4, "expected ';'")
        self.assertError('!!ARBvp1.0\nTEMP t;\nSWZ t, -vertex.position, x, y, '
                         'z, w;\n' + OK_TAIL, 3, 'SWZ takes the sign')
        self.assertError('!!ARBvp1.0\nTEMP t;\nSWZ t, vertex.position, x, y, '
                         '2, w;\n' + OK_TAIL, 3, 'extended swizzle')
        self.assertError('!!ARBvp1.0\nPARAM a[3] = { 1, 2 };\n' + OK_TAIL, 2,
                         'declared with 3 entries')
        self.assertError('!!ARBvp1.0\nPARAM a[] = { 1, 2 };\nTEMP t;\n'
                         'MOV t, a[2];\n' + OK_TAIL, 4, 'outside array')
        self.assertError('!!ARBvp1.0\nTEMP t; # caf\xe9\n' + OK_TAIL, 2,
                         'plain ASCII')
        self.assertError('!!ARBvp1.0\nPARAM k = 1e60;\nTEMP t;\n'
                         'MOV t, k;\n' + OK_TAIL, 4, 'single precision')
        self.assertError('!!ARBvp1.0\nTEMP t;\nMOV t, vertex.position @;\n' +
                         OK_TAIL, 3, 'unexpected character')


# ===========================================================================
# Fuzz: random programs from the whole v1 subset
# ===========================================================================


class ProgramGenerator(object):
    """Random valid v1 programs: every instruction, swizzles, negation,
    masks, temporaries, attributes, literals, local/env, matrix rows."""

    OPS = ['ABS', 'ADD', 'DP3', 'DP4', 'DPH', 'DST', 'EX2', 'EXP', 'FLR',
           'FRC', 'LG2', 'LIT', 'LOG', 'MAD', 'MAX', 'MIN', 'MOV', 'MUL',
           'POW', 'RCP', 'RSQ', 'SGE', 'SLT', 'SUB', 'SWZ', 'XPD']

    def __init__(self, rng):
        self.rng = rng

    def literal(self):
        return '%g' % (self.rng.randint(-64, 64) / 16.0)

    def register(self, temps, suffix=True):
        """-> (text, two_components_only).  A bare scalar literal only
        where no suffix follows ("2.x" would lex as "2." "x")."""
        rng = self.rng
        k = rng.random()
        if k < 0.35 and temps:
            return rng.choice(temps), False
        if k < 0.55:
            return rng.choice(['vertex.position', 'vertex.normal',
                               'vertex.color']), False
        if k < 0.62:
            return 'vertex.texcoord[%d]' % rng.randint(0, 5), True
        if k < 0.72:
            return 'program.local[%d]' % rng.randint(0, 6), False
        if k < 0.78:
            return 'program.env[%d]' % rng.randint(0, 6), False
        if k < 0.88:
            name = rng.choice(['modelview', 'projection', 'mvp', 'texture',
                               'texture[%d]' % rng.randint(1, 5)])
            mod = rng.choice(['', '.inverse', '.transpose', '.invtrans'])
            return 'state.matrix.%s%s.row[%d]' % (name, mod,
                                                  rng.randint(0, 3)), False
        if k < 0.94 or suffix:
            return '{%s}' % ', '.join(self.literal() for _ in
                                      range(rng.randint(1, 4))), False
        return self.literal().lstrip('-'), False

    def vector_src(self, temps):
        rng = self.rng
        k = rng.random()
        reg, two = self.register(temps, suffix=k >= 0.3)
        comps = 'xy' if two else 'xyzw'
        sign = rng.choice(['', '', '-', '+'])
        if k < 0.3 and not two:
            suffix = ''
        elif k < 0.5:
            suffix = '.' + rng.choice(comps)
        else:
            suffix = '.' + ''.join(rng.choice(comps) for _ in range(4))
        return sign + reg + suffix

    def scalar_src(self, temps):
        reg, two = self.register(temps)
        sign = self.rng.choice(['', '-'])
        return sign + reg + '.' + self.rng.choice('xy' if two else 'xyzw')

    def swz_src(self, temps):
        rng = self.rng
        reg, two = self.register(temps, suffix=False)
        sels = ['0', '1'] + list('xy' if two else 'xyzw')
        return reg + ', ' + ', '.join(rng.choice(['', '-', '+']) +
                                      rng.choice(sels) for _ in range(4))

    def mask(self):
        m = self.rng.randint(1, 15)
        return ''.join('xyzw'[c] for c in range(4) if m >> c & 1)

    def program(self):
        rng = self.rng
        temps = ['t%d' % i for i in range(rng.randint(1, 5))]
        lines = ['!!ARBvp1.0', 'TEMP %s;' % ', '.join(temps)]
        for t in temps:
            lines.append('MOV %s, %s;' % (t, self.vector_src([])))
        lines.append('ADD %s, %s, vertex.position;' % (temps[0], temps[0]))
        outputs = ['result.color', 'result.color.secondary',
                   'result.fogcoord', 'result.pointsize'] + \
            ['result.texcoord[%d]' % n for n in range(6)]
        for _ in range(rng.randint(4, 24)):
            op = rng.choice(self.OPS)
            if rng.random() < 0.3:
                dst = rng.choice(outputs)
            else:
                dst = rng.choice(temps)
            if rng.random() < 0.5:
                dst += '.' + self.mask()
            if op == 'SWZ':
                srcs = [self.swz_src(temps)]
            elif op in ('EX2', 'EXP', 'LG2', 'LOG', 'RCP', 'RSQ'):
                srcs = [self.scalar_src(temps)]
            elif op == 'POW':
                srcs = [self.scalar_src(temps), self.scalar_src(temps)]
            elif op == 'MAD':
                srcs = [self.vector_src(temps) for _ in range(3)]
            elif op in ('ABS', 'FLR', 'FRC', 'LIT', 'MOV'):
                srcs = [self.vector_src(temps)]
            else:
                srcs = [self.vector_src(temps) for _ in range(2)]
            lines.append('%s %s, %s;' % (op, dst, ', '.join(srcs)))
        lines.append('DP4 result.position.x, state.matrix.mvp.row[0], %s;'
                     % temps[0])
        lines.append('MOV result.position.yzw, %s;' % rng.choice(temps))
        lines.append('END')
        return '\n'.join(lines) + '\n'


class TestFuzz(unittest.TestCase):

    def test_random_programs(self):
        rng = random.Random(2026)
        gen = ProgramGenerator(rng)
        done = 0
        refused = 0
        for k in range(400):
            text = gen.program()
            try:
                vpc.compile_program(text)
            except vpc.CompileError as e:
                # only texcoord z/w reads through odd ops may be refused
                self.assertIn('only 2 texture', e.msg, text)
                refused += 1
                continue
            try:
                run_both(text, n=6, seed=k, modes=(False,))
            except AssertionError as e:
                self.fail('program %d:\n%s\n%s' % (k, text, e))
            done += 1
        self.assertGreater(done, 300)


if __name__ == '__main__':
    unittest.main()
