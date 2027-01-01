#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Finds the vector programs of a game that only move and light a strip's vertices, and writes code that leaves that to GX.
Those that bend vertices by a model's joints are written in paired singles.

  vu_strips.py <folder of VU1 recordings> <out.cpp> [--leave <file>] [--list]

The recordings are explore.py's (<key>_<entry>.bin, 16 KiB of VU1's code memory). Every program is run as expressions
(vu_sym.py), once for every way its tests of fixed words lead. A way is taken when

  * it reads its vertices behind a quadword whose W is their number, at VI1 (a program another one calls) or at the VIF's TOP;
  * it writes one packet, a triangle strip of ST, RGBAQ and XYZF2, one vertex for every vertex it reads, and kicks it;
  * X, Y, Z and W are rows times the vertex's place, divided by W: that becomes GX's position matrix and projection;
  * a triangle is left out (ADC) only where the vertex's own word says so, where a vertex lies outside the GS's range, its own or
    the one before its three (GX clips there) or where the triangle turns clockwise (GX culls). Random strips are put through the program for this;

The registers it leaves are set where they do not depend on the vertices. The others stay as they were: programs start from
what was loaded for them, not from what the last one worked out. The check below fills them with junk, and the game's run has
to stay the same.

Lights of the usual form (up to three rows times the normal, not below 0, times a colour, and an ambient one) become GX's
lights, a texture's coordinates made from the normal GX's coordinate generation. What else a vertex needs (an alpha from a
highlight, say) is written out as C++, worked out by the processor.

A program that draws nothing but bends vertices in place, each by the matrices of up to four joints and their weights, is told
to wii/gs/vu_bend.hpp, which does it in the Wii's paired singles: GX cannot add matrices up. What was read out of it is tried on
random vertices first.

Each way is compiled with the numbers it takes for granted as a test, and falls back to the translated program when they do
not hold (wii/gs/vu_strips.hpp). ps2check with PS2_VU_STRIP_CHECK=<file> holds every strip against the packet the
translated program makes, and --leave names the programs (keys, a line each) to be left as they are.
"""
import argparse
import concurrent.futures
import random
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import vu_sym  # noqa: E402
from vu_sym import K, K0, K1, LANES, flat, is_int, isk, mk  # noqa: E402

sys.setrecursionlimit(20000)
TOP, OUT, ROOM = 400, 700, 160
# How the program that is looked at gets its places: called by another one with the vertices' in VI1 and the packet's in VI2, or
# started by the VIF, the vertices at its TOP (XTOP) and the packet where the program itself says, top + n or a fixed place.
CALLED, OUT_FROM = True, ('vi2', 0)
PAIRS = 6000
RETURN = 0x80  # (the jump back a run is given; the address itself is looked up when the code is written)


class No(Exception):
    """Why a program stays as it is."""


# ---- what an expression is made of --------------------------------------------------------------------------------------
def parts(e):
    if not isinstance(e, tuple):
        return ()
    return e[1:] if e and isinstance(e[0], str) else e


def leaves(e, out=None, seen=None):
    out, seen = (set() if out is None else out), (set() if seen is None else seen)
    work = [e]
    while work:
        x = work.pop()
        if not isinstance(x, tuple) or id(x) in seen:
            continue
        seen.add(id(x))
        if x and x[0] in ('r', 'in', 'acc0', 'vi', 'I0', 'Q0', 'P0', 'rand', 'fs', 'fcget'):
            out.add(x)
            if x[0] != 'in' or x[1] != 'A?':
                continue
        work.extend(parts(x))
    return out


_moves = {}


def moves(e):
    """Whether it depends on the vertices (the quadwords behind the header)."""
    if not isinstance(e, tuple):
        return False
    r = _moves.get(id(e))
    if r is None:
        r = _moves[id(e)] = any(x[0] == 'in' and x[1] != 'M' and not (x[1] == 'T' and x[2] == 0) for x in leaves(e))
    return r


# ---- running a program ---------------------------------------------------------------------------------------------------
TRUTH = {0x28: lambda a, b: a == b, 0x29: lambda a, b: a != b}


def signed(v):
    v &= 0xFFFF
    return v - 0x10000 if v & 0x8000 else v


def decides(op, v):
    if op in TRUTH:
        return TRUTH[op](v[0] & 0xFFFF, v[1] & 0xFFFF)
    s = signed(v[0])
    return {0x2C: s < 0, 0x2D: s > 0, 0x2E: s <= 0, 0x2F: s >= 0}[op]


class Run(vu_sym.Machine):
    """A run that follows `way` at the tests of fixed words and, with `env`, real numbers at those of the vertices."""

    def __init__(self, code, entry, count, way=(), env=None):
        super().__init__(code, entry, top=TOP, out=OUT, count=count, max_pairs=PAIRS)
        self.way, self.env, self.held, self.tests, self.calls_top = list(way), env, {}, [], False
        self.moving = []
        if not CALLED:
            self.vi[1], self.vi[2] = mk('vi', 1), mk('vi', 2)

    def lower(self, w, pc):
        seen = len(self.events)
        if w >> 25 == 0x40 and w & 0x3C == 0x3C and ((w >> 4) & 0x7C) | (w & 3) == 0x68:
            self.calls_top = True
        r = super().lower(w, pc)
        if len(self.events) == seen or self.events[-1][0] != 'branch?':
            return r
        _, _, op, values, taken, target = self.events[-1]
        if any(moves(v) for v in values):
            self.moving.append((pc, op, values))
            taken = self.turn(op, values, taken)
        else:
            kind = 0x28 if op == 0x29 else op
            key = (kind, values)
            if key not in self.held:
                self.held[key] = self.way.pop(0) if self.way else decides(kind, [0 if not is_int(v) else v for v in values])
                self.tests.append((kind, values, self.held[key]))
            taken = self.held[key] != (op == 0x29)
        return ('jump', target) if taken else None

    def turn(self, op, values, taken):
        return taken if self.env is None else decides(op, [self.env.word(v) for v in values])


def ways(code, entry, limit=24):
    """Every way through the tests of fixed words: (the truths, the run)."""
    todo, found = [()], []
    while todo and len(found) < limit:
        way = todo.pop(0)
        m = Run(code, entry, 8, way)
        m.run()
        if len(found) == 3 and not any(e[0] == 'kick' for _, r in found for e in r.events):
            break
        truths = tuple(t for _, _, t in m.tests)
        found.append((truths, m))
        if len(truths) > 8:
            continue
        for i in range(len(way), len(truths)):
            todo.append(truths[:i] + (not truths[i],))
    return found


# ---- expressions as numbers ----------------------------------------------------------------------------------------------
def bits_of(f):
    try:
        return struct.unpack('<I', struct.pack('<f', f))[0]
    except OverflowError:
        return 0x7F7FFFFF if f > 0 else 0xFF7FFFFF


class Env:
    """Numbers for what a run starts with: floats, or whole words where `words` has the leaf."""

    def __init__(self, floats, words, default):
        self.floats, self.words, self.default, self.memo = floats, words, default, {}

    def leaf(self, e):
        if e in self.words:
            return ('w', self.words[e])
        if e not in self.floats:
            self.floats[e] = self.default()
        return ('f', self.floats[e])

    def value(self, e):
        if is_int(e):
            return ('w', e & 0xFFFFFFFF)
        r = self.memo.get(e)
        if r is None:
            r = self.memo[e] = self.work(e)
        return r

    def number(self, e):
        k, v = self.value(e)
        return v if k == 'f' else struct.unpack('<f', struct.pack('<I', v))[0]

    def word(self, e):
        k, v = self.value(e)
        return v & 0xFFFFFFFF if k == 'w' else bits_of(v)

    def work(self, e):
        t, f, w = e[0], self.number, self.word
        if t == 'k':
            return ('f', e[1])
        if t in ('r', 'in', 'acc0', 'vi', 'I0', 'Q0', 'P0'):
            return self.leaf(e)
        if t == 'add': return ('f', f(e[1]) + f(e[2]))
        if t == 'sub': return ('f', f(e[1]) - f(e[2]))
        if t == 'mul': return ('f', f(e[1]) * f(e[2]))
        if t == 'neg': return ('f', -f(e[1]))
        if t == 'abs': return ('f', abs(f(e[1])))
        if t == 'max': return self.value(e[1]) if f(e[1]) >= f(e[2]) else self.value(e[2])
        if t == 'min': return self.value(e[1]) if f(e[1]) <= f(e[2]) else self.value(e[2])
        if t == 'div': return ('f', f(e[1]) / (f(e[2]) or 1e-30))
        if t == 'sqrt': return ('f', abs(f(e[1])) ** 0.5)
        if t == 'rsqrt': return ('f', f(e[1]) / (abs(f(e[2])) ** 0.5 or 1e-30))
        if t == 'esqrt': return ('f', abs(f(e[1])) ** 0.5)
        if t == 'ersqrt': return ('f', 1.0 / (abs(f(e[1])) ** 0.5 or 1e-30))
        if t == 'ercpr': return ('f', 1.0 / (f(e[1]) or 1e-30))
        if t in ('esadd', 'ersadd', 'eleng', 'erleng'):
            s = sum(f(x) ** 2 for x in e[1:])
            return ('f', {'esadd': s, 'ersadd': 1.0 / (s or 1e-30), 'eleng': s ** 0.5, 'erleng': 1.0 / (s ** 0.5 or 1e-30)}[t])
        if t == 'itof':
            v = w(e[2])
            return ('f', (v - (1 << 32) if v >> 31 else v) / (1 << e[1]))
        if t == 'ftoi': return ('w', int(max(-2147483648, min(2147483647, f(e[2]) * (1 << e[1])))) & 0xFFFFFFFF)
        if t == 'bits': return ('w', w(e[1]))
        if t == 'lo16': return ('w', w(e[1]) & 0xFFFF)
        if t == 'itov': return ('w', w(e[1]) & 0xFFFF)
        if t in ('iadd', 'isub', 'iand', 'ior'):
            a, b = w(e[1]), w(e[2])
            return ('w', {'iadd': a + b, 'isub': a - b, 'iand': a & b, 'ior': a | b}[t] & 0xFFFF)
        if t in ('fcand', 'fceq', 'fcor'):
            all_bits = 0
            for entry in e[2]:
                if entry[0] != 'clipent':
                    raise No('sets the clip flags itself')
                limit = abs(f(entry[2]))
                bits = 0
                for i, x in enumerate(entry[1]):
                    bits |= (f(x) > limit) << (2 * i) | (f(x) < -limit) << (2 * i + 1)
                all_bits = ((all_bits << 6) | bits) & 0xFFFFFF
            return ('w', int({'fcand': all_bits & e[1] != 0, 'fceq': all_bits == e[1], 'fcor': all_bits | e[1] == 0xFFFFFF}[t]))
        if t in ('fmand', 'fmeq', 'fmor'):
            if not e[2]:
                raise No('reads the flags of sums made before it')
            values, lanes = e[2]
            flags = 0
            for l in lanes:
                v = f(values[l])
                flags |= (v == 0) << (3 - l) | (v < 0) << (7 - l)
            m = w(e[1]) & 0xFFFF
            return ('w', {'fmand': flags & m, 'fmeq': int(flags == m), 'fmor': flags | m}[t])
        raise No(f'works with {t}')


# ---- the form of a way ---------------------------------------------------------------------------------------------------
def total(terms):
    r = None
    for x in terms:
        r = x if r is None else vu_sym.add(r, x)
    return K0 if r is None else r


def affine(e, var):
    """e = the sum of coefficient[v] v over the atoms var() names, and a constant; coefficients fixed. None: it is not."""
    memo = {}

    def go(x):
        if not isinstance(x, tuple):
            return None
        r = memo.get(id(x), 0)
        if r == 0:
            r = memo[id(x)] = work(x)
        return r

    def work(x):
        if var(x):
            return {x: K1}
        if not moves(x):
            return {None: x}
        t = x[0]
        if t in ('add', 'sub'):
            a, b = go(x[1]), go(x[2])
            if a is None or b is None:
                return None
            r = dict(a)
            for k, c in b.items():
                if t == 'add':
                    r[k] = vu_sym.add(r[k], c) if k in r else c
                else:
                    r[k] = vu_sym.sub(r.get(k, K0), c)
            return r
        if t == 'neg':
            a = go(x[1])
            return a and {k: vu_sym.sub(K0, c) for k, c in a.items()}
        if t == 'mul':
            a, b = go(x[1]), go(x[2])
            if a is None or b is None:
                return None
            if set(b) != {None}:
                a, b = b, a
            if set(b) != {None}:
                return None
            return {k: vu_sym.mul(c, b[None]) for k, c in a.items()}
        return None

    return go(e)


def over_w(e):
    """e = A * (1 / W): (A, W), A with the factors left."""
    factors = flat(e, 'mul')
    at = [i for i, x in enumerate(factors) if isinstance(x, tuple) and x[0] == 'div' and x[1] == K1 and moves(x[2])]
    if len(at) != 1:
        return None
    rest = [x for i, x in enumerate(factors) if i != at[0]]
    r = K1
    for x in rest:
        r = vu_sym.mul(r, x)
    return r, factors[at[0]][2]


class Form:
    """One way through a program, as what GX is told."""


def of_vertex(stride, v):
    """Atoms of vertex v: a word of its quadwords."""
    first = 1 + v * stride
    return lambda x: x[0] == 'in' and x[1] == 'T' and first <= x[2] < first + stride


def row_of(e, atoms, what):
    """The four numbers of a row over the three atoms."""
    a = affine(e, lambda x: x in atoms)
    if a is None or not set(a) <= {None, *atoms}:
        raise No(f'{what} is not a row times one vector')
    return [a.get(x, K0) for x in atoms] + [a.get(None, K0)]


def packet(m, count, stride):
    """A vertex's three quadwords for every vertex, and the words of the packet that are not a vertex's."""
    words = {(q - OUT, l): v for (q, l), v in m.mem.items() if OUT <= q < OUT + ROOM}
    first = min((q for (q, _), v in words.items() if moves(v)), default=None)
    if first is None or first < 1:
        raise No('makes no packet of vertices')
    tag = first - 1
    vertices = [{(k, l): words.pop((first + v * 3 + k, l), None) for k in range(3) for l in range(4)} for v in range(count)]
    if any(moves(v) for v in words.values()) or any(q > tag for q, _ in words):
        raise No('its packet is not one strip of three quadwords a vertex')
    return tag, words, vertices


def form_of(code, entry, truths, m):
    f = Form()
    if any(e[0] in ('store?', 'limit') for e in m.events) or m.trace[-1] is None:
        raise No('writes where the vertices say, or does not end')
    kicks = [e for e in m.events if e[0] == 'kick']
    if len(kicks) != 1 or kicks[0][2] != OUT:
        raise No('does not kick one packet')
    ends = [e for e in m.events if e[0] in ('jr', 'ebit')]
    if len(ends) != 1 or ends[0][0] == 'jr' and ends[0][2] not in (mk('vi', 15), RETURN // 8):
        raise No('does not end, or go back to its caller, in one place')
    f.ends_at = None if ends[0][0] == 'jr' else (m.trace[-1] + 8) & 16383
    reads = sorted({x[2] for (q, _), v in m.mem.items() if OUT <= q < OUT + ROOM for x in leaves(v) if x[0] == 'in' and x[1] == 'T' and x[2]})
    if not reads:
        raise No('makes no packet of vertices')
    fits = []
    for s in range(1, 9):
        try:
            tag, head, vertices = packet(m, m.count, s)
        except No:
            raise
        own = [{x[2] for w in v.values() for x in leaves(w) if x[0] == 'in' and x[1] == 'T' and x[2]} for v in vertices]
        # (of a strip's vertices each reads its own quadwords; the no-draw bit's history is not in the words here)
        if all(o and all(1 + i * s <= q < 1 + (i + 1) * s for q in o) for i, o in enumerate(own)):
            fits.append(s)
    if not fits:
        raise No('a vertex is made of more than one of its input')
    f.stride = max(fits) if len(fits) == 1 else min(fits)
    f.tag, head, vertices = packet(m, m.count, f.stride)
    # (the same form for other counts: nothing of it was the count's)
    f.truths = truths
    f.tests = m.tests
    f.calls_top = m.calls_top
    f.trace = set(m.trace)
    j = 4
    for count in (3, 4, 5, 7, 12):
        other = Run(code, entry, count, truths)
        other.run()
        f.trace |= set(other.trace)
        if [t[:2] for t in other.tests] != [t[:2] for t in m.tests]:
            raise No('takes another way for another count')
        t2, head2, v2 = packet(other, count, f.stride)
        if t2 != f.tag or set(head2) != set(head) or any(a != b for a, b in ((head[k], head2[k]) for k in head if k != (f.tag, 0))) or \
                head2.get((f.tag, 0)) != count | 0x8000:
            raise No('does not count its vertices in the tag')
        if [shift(v, i - j, f.stride) for i, v in enumerate(v2)] != [vertices[j]] * count:
            raise No('a vertex is not made as the others are')
        if fixed_stores(other, f.stride) != fixed_stores(m, f.stride) or scratch(other, f.stride) != scratch(m, f.stride):
            raise No('stores more than its packet')
    if head.pop((f.tag, 0), None) != m.count | 0x8000:
        raise No('does not count its vertices in the tag')
    f.head = head
    f.stores = fixed_stores(m, f.stride)
    f.scratch = scratch(m, f.stride)
    v = vertices[j]
    own = of_vertex(f.stride, j)
    if any(v[k] is None for k in ((0, 0), (0, 1), (0, 2), (1, 0), (1, 1), (1, 2), (1, 3), (2, 0), (2, 1), (2, 2), (2, 3))):
        raise No('leaves a word of a vertex out')
    # the place
    rows = {}
    for l, name in enumerate('xyz'):
        e = v[2, l]
        if not (isinstance(e, tuple) and e[0] == 'ftoi' and e[1] == 4):
            raise No('its place is not made of sixteenths')
        divided = over_w(e[2])
        if not divided:
            raise No('its place is not divided by W')
        rows[name] = divided[0]
        if rows.setdefault('w', divided[1]) != divided[1]:
            raise No('X, Y and Z are not divided by one W')
    atoms = sorted({x for e in rows.values() for x in leaves(e) if own(x)}, key=lambda x: (x[2], x[3]))
    if len(atoms) != 3:
        raise No('its place is not made of three numbers')
    f.place = atoms
    f.rows = {name: row_of(e, atoms, 'its place') for name, e in rows.items()}
    w = rows['w']
    # the texture
    q = v[0, 2]
    if q != mk('div', K1, w):
        raise No('Q is not one over W')
    st = [over_w(v[0, l]) for l in (0, 1)]
    if not all(st) or any(x[1] != w for x in st):
        raise No('S and T are not times Q')
    f.st = [x[0] for x in st]
    # the colour
    f.colour = [v[1, l] for l in range(4)]
    f.light = lights_of(f.colour, own)
    f.env = None
    if f.light:
        normal = f.light['normal']
        if f.light['held'] == 128.0:
            # (an environment map: the coordinates from the normal and the colour held to half)
            try:
                f.env = [row_of(x, normal, 'its texture') for x in f.st]
            except No:
                f.light = None
    # the word with the no-draw bit
    f.cut, f.or_fixed, f.fog = None, [], []
    for x in flat(v[2, 3], 'ior'):
        if not moves(x):
            f.or_fixed.append(x)
        elif x[0] == 'iand' and 0x8000 in x[1:]:
            y = x[1] if x[2] == 0x8000 else x[2]
            if f.cut or not (isinstance(y, tuple) and y[0] == 'lo16' and own(y[1])):
                raise No('its no-draw bit is not a word of the vertex')
            f.cut = y[1]
        elif x[0] == 'lo16' and x[1][0] == 'ftoi':
            f.fog.append(x)
        else:
            raise No('its no-draw bit is made of something else')
    f.atoms = {x for e in v.values() if e is not None for x in leaves(e) if own(x)}
    f.vertex = j
    return f


def scratch(m, stride):
    """The words of its own vertices a program stores into (numbers it works out first and reads back): none of the vertices
    once the strip is drawn, so they are not stored. The check fills them with junk."""
    found = {}
    for (q, l), v in m.mem.items():
        if TOP < q <= TOP + m.count * stride and moves(v):
            found.setdefault(((q - TOP - 1) % stride, l), set()).add((q - TOP - 1) // stride)
    if any(len(v) != m.count for v in found.values()):
        raise No('stores into some of its vertices')
    return sorted(found)


def fixed_stores(m, stride):
    own = {(q, l) for q in range(TOP + 1, TOP + 1 + m.count * stride) for l in range(4)}
    r = {k: v for k, v in m.mem.items() if not OUT <= k[0] < OUT + ROOM and not (k in own and moves(v))}
    if any(moves(v) or TOP <= k[0] < TOP + 300 for k, v in r.items()):
        raise No('stores something of the vertices beside its packet')
    return r


def shift(words, by, stride):
    """A vertex's words written for the vertex `by` before it."""
    memo = {}

    def go(x):
        if not isinstance(x, tuple):
            return x
        r = memo.get(id(x))
        if r is None:
            if x and x[0] == 'in' and x[1] == 'T' and x[2]:
                r = mk('in', 'T', x[2] - by * stride, x[3])
            elif not x or not isinstance(x[0], str):
                r = tuple(go(y) for y in x)
            else:
                r = mk(x[0], *(go(y) for y in x[1:]))
            memo[id(x)] = r
        return r
    return {k: go(v) for k, v in words.items()}


def lights_of(colour, own):
    """Red, green and blue as three lights GX can work out, or None."""
    held, sums = None, []
    for e in colour[:3]:
        if not (isinstance(e, tuple) and e[0] == 'ftoi' and e[1] == 0 and isinstance(e[2], tuple) and e[2][0] == 'min'):
            return None
        a, b = e[2][1:]
        if isk(a):
            a, b = b, a
        if not isk(b) or b[1] not in (255.0, 128.0) or (held or b[1]) != b[1]:
            return None
        held = b[1]
        sums.append(a)
    lit = lambda x: x[0] == 'max' and moves(x) and K0 in x[1:]
    sums = [affine(e, lit) for e in sums]
    if any(s is None for s in sums):
        return None
    sides = []
    for s in sums:
        sides += [x for x in s if x is not None and x not in sides]
    if not 1 <= len(sides) <= 3:
        return None
    inside = [x[1] if x[2] == K0 else x[2] for x in sides]
    normal = sorted({x for e in inside for x in leaves(e) if own(x)}, key=lambda x: (x[2], x[3]))
    if len(normal) != 3:
        return None
    try:
        rows = [row_of(e, normal, 'a light') for e in inside]
    except No:
        return None
    if any(r[3] != K0 for r in rows):
        return None
    return dict(held=held, normal=normal, rows=rows, colours=[[s.get(x, K0) for s in sums] for x in sides], ambient=[s.get(None, K0) for s in sums])


# ---- which triangles are left out, by trying -----------------------------------------------------------------------------
def try_strips(code, entry, f, seed):
    """Whether triangles are left out by their turn: None, or the turn (1: what GX culls). No: by something else."""
    rng = random.Random(seed)
    count, seen = 10, {'in': 0, 'turned': 0, 'out': 0}
    possible = {None, 1, -1}
    for turn in range(36):
        floats, words = {}, {}
        plain = {x for r in f.rows.values() for x in r if not isk(x)}
        if not all(x[0] in ('r', 'in') for x in plain):
            raise No('its matrix is worked out by the program itself')
        # a camera: W grows with the third number, X and Y lie on the screen or around it
        spread = (700.0, 700.0, 4000.0)[turn % 3]
        centre = 2048.0
        pick = {'x': [spread, rng.uniform(-50, 50), centre, centre * 3], 'y': [rng.uniform(-50, 50), spread, centre, centre * 3],
                'z': [0.0, 0.0, 9e5, 1e6], 'w': [0.0, 0.0, 1.0, 3.0]}
        for name, r in f.rows.items():
            for leaf, value in zip(r, pick[name]):
                if not isk(leaf) and floats.setdefault(leaf, value) != value:
                    raise No('its matrix uses a number twice')
        for v in range(count):
            at = 1 + v * f.stride
            for a, x in zip(f.place, (rng.uniform(-2.5, 2.5), rng.uniform(-2.5, 2.5), rng.uniform(-0.5, 3.0))):
                floats[mk('in', 'T', x and a[2] - (1 + f.vertex * f.stride) + at, a[3])] = x
            if f.cut:
                words[mk('in', 'T', f.cut[2] - (1 + f.vertex * f.stride) + at, f.cut[3])] = rng.choice((0, 0, 0, 0x8000))
        for x in f.or_fixed:
            for leaf in leaves(x):
                words[leaf] = rng.randrange(0x100)
        # (the fog is a number from 0 to 255: one below 0 would be a no-draw bit)
        for x in f.fog:
            for leaf in leaves(x):
                if not moves(leaf):
                    floats.setdefault(leaf, rng.uniform(0, 1))
        for test, values, _ in f.tests:
            for x in values:
                for leaf in leaves(x):
                    words.setdefault(leaf, 0)
        env = Env(floats, words, lambda: rng.uniform(-1, 1))
        m = Run(code, entry, count, f.truths)
        m.run()
        for _, _, values in m.moving:  # (the limits of the range: the numbers the CLIPs compare with)
            for value in values:
                for entry_ in clips(value):
                    limit = entry_[2]
                    if not isk(limit) and not moves(limit):
                        for leaf in leaves(limit):
                            floats[leaf] = 1.6e7
        m = Run(code, entry, count, f.truths, env)
        m.run()
        _, _, vertices = packet(m, count, f.stride)
        at, cut, inside = [], [], []
        for v in range(count):
            own = [floats[mk('in', 'T', a[2] - (1 + f.vertex * f.stride) + 1 + v * f.stride, a[3])] for a in f.place]
            x, y, z, w = (sum(env.number(c) * o for c, o in zip(f.rows[n], [*own, 1.0])) for n in 'xyzw')
            at.append((x / w, y / w))
            inside.append(1.0 < x / w < 4094.0 and 1.0 < y / w < 4094.0 and z > 0)
            word = f.cut and words[mk('in', 'T', f.cut[2] - (1 + f.vertex * f.stride) + 1 + v * f.stride, f.cut[3])]
            cut.append((env.word(vertices[v][2, 3]) >> 15 & 1, bool(word)))
        for v in range(2, count):
            (ax, ay), (bx, by), (cx, cy) = at[v - 2:v + 1]
            area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax)
            if abs(area) < 1.0:
                continue
            side = (1 if area > 0 else -1) * (-1 if v & 1 else 1)
            left_out, said = cut[v]
            if said:
                if not left_out:
                    raise No('draws a triangle its vertex leaves out')
            elif not all(inside[max(v - 3, 0):v + 1]):  # (some programs leave out one triangle more behind such a vertex)
                seen['out'] += 1
            else:
                seen['in'] += 1
                seen['turned'] += left_out
                possible = {p for p in possible if (p is not None and side == p) == bool(left_out)}
                if not possible:
                    raise No('leaves triangles out by a test of its own')
    if seen['in'] < 30 or len(possible) != 1:
        raise No('no strip could be tried')
    return possible.pop()


def clips(e):
    out, seen, work = [], set(), [e]
    while work:
        x = work.pop()
        if not isinstance(x, tuple) or id(x) in seen:
            continue
        seen.add(id(x))
        if x and x[0] == 'clipent':
            out.append(x)
        work.extend(parts(x))
    return out


def spans(pcs, most):
    """The pairs as at most `most` runs of bytes: the narrowest gaps are taken in."""
    runs = []
    for pc in sorted(pcs):
        if runs and runs[-1][1] == pc:
            runs[-1][1] = pc + 8
        else:
            runs.append([pc, pc + 8])
    while len(runs) > most:
        i = min(range(1, len(runs)), key=lambda k: runs[k][0] - runs[k - 1][1])
        runs[i - 1][1] = runs.pop(i)[1]
    return [(a, b - a) for a, b in runs]


def body_hash(code, ranges):
    h = 0x811C9DC5
    for first, size in ranges:
        for i in range(size):
            h = ((h ^ code[(first + i) & 16383]) * 0x01000193) & 0xFFFFFFFF
    return h


# ---- the code ------------------------------------------------------------------------------------------------------------
class Writer:
    """C++ for expressions: each once, in the order they are needed. f: a float, w: a word of 32 bits."""

    def __init__(self, leaf, prefix, outer=None):
        self.leaf, self.prefix, self.outer = leaf, prefix, outer
        self.lines, self.names = [], {}

    def keep(self, e, kind, text):
        name = f'{self.prefix}{len(self.names)}'
        self.names[e, kind] = name
        self.lines.append(f'const {"float" if kind == "f" else "std::uint32_t"} {name} = {text};')
        return name

    def f(self, e):
        if is_int(e): return f'number({e & 0xFFFFFFFF}u)'
        if isk(e): return literal(e[1])
        if self.outer and not moves(e): return self.outer.f(e)
        if (e, 'f') in self.names: return self.names[e, 'f']
        t, f = e[0], self.f
        if t in ('r', 'in', 'I0', 'Q0', 'P0', 'acc0'): text = self.leaf(e, 'f')
        elif t in ('add', 'sub', 'mul'): text = f'{f(e[1])} {dict(add="+", sub="-", mul="*")[t]} {f(e[2])}'
        elif t == 'neg': text = f'-{f(e[1])}'
        elif t in ('max', 'min'): text = f'{"most" if t == "max" else "least"}({f(e[1])}, {f(e[2])})'
        elif t == 'div': text = f'{f(e[1])} / {f(e[2])}'
        elif t in ('esadd', 'ersadd', 'eleng', 'erleng'):
            s = ' + '.join(f'{f(x)} * {f(x)}' for x in e[1:])
            text = {'esadd': s, 'ersadd': f'1.0f / ({s})', 'eleng': f'std::sqrt({s})', 'erleng': f'1.0f / std::sqrt({s})'}[t]
        elif t == 'esqrt': text = f'std::sqrt(std::fabs({f(e[1])}))'
        elif t == 'ersqrt': text = f'1.0f / std::sqrt(std::fabs({f(e[1])}))'
        elif t == 'ercpr': text = f'1.0f / {f(e[1])}'
        elif t == 'sqrt': text = f'std::sqrt(std::fabs({f(e[1])}))'
        elif t == 'rsqrt': text = f'{f(e[1])} / std::sqrt(std::fabs({f(e[2])}))'
        elif t == 'abs': text = f'std::fabs({f(e[1])})'
        elif t == 'itof': text = f'static_cast<float>(static_cast<std::int32_t>({self.w(e[2])})) * {literal(1.0 / (1 << e[1]))}'
        elif t in ('bits', 'ftoi', 'itov', 'lo16'): text = f'number({self.w(e)})'
        else: raise No(f'works with {t}')
        return self.keep(e, 'f', text)

    def w(self, e):
        if is_int(e): return f'{e & 0xFFFFFFFF}u'
        if isk(e): return f'{bits_of(e[1])}u'
        if self.outer and not moves(e): return self.outer.w(e)
        if (e, 'w') in self.names: return self.names[e, 'w']
        t, w = e[0], self.w
        if t in ('r', 'in', 'vi', 'I0', 'Q0', 'P0', 'acc0'): text = self.leaf(e, 'w')
        elif t == 'bits': return w(e[1])
        elif t in ('lo16', 'itov'): text = f'{w(e[1])} & 0xFFFFu'
        elif t in ('iadd', 'isub', 'iand', 'ior'):
            b = e[2] & 0xFFFF if is_int(e[2]) else e[2]
            text = f'({w(e[1])} {dict(iadd="+", isub="-", iand="&", ior="|")[t]} {w(b)}) & 0xFFFFu'
        elif t == 'ftoi' and e[1] == 0 and e[2][0] == 'mul' and any(x[0] == 'itof' and x[1] == 0 and moves(x) and not moves(y) for x, y in (e[2][1:], e[2][:0:-1])):
            # (a colour's whole number times one that is mostly 1: nothing to convert then)
            x, y = e[2][1:] if e[2][1][0] == 'itof' else e[2][:0:-1]
            n, k = w(x[2]), self.f(y)
            text = f'{k} == 1.0f ? {n} : whole(static_cast<float>(static_cast<std::int32_t>({n})) * {k})'
        elif t == 'ftoi': text = f'whole({self.f(e[2])} * {literal(float(1 << e[1]))})'
        else: text = f'bits({self.f(e)})'
        return self.keep(e, 'w', text)


def literal(v):
    text = repr(float(v))
    return text + 'f' if 'inf' not in text and 'nan' not in text else 'number(0x7F7FFFFFu)'


def fixed_leaf(e, kind):
    t = e[0]
    if t == 'vi': return f'r.vi[{e[1]}]'
    if t == 'r': return f'{"reg" if kind == "f" else "reg_word"}(r, {e[1]}, {e[2]})'
    if t == 'in' and e[1] == 'M':
        if OUT <= e[2] < OUT + ROOM:
            return f'{"mem_f" if kind == "f" else "mem_w"}(mem, out + {e[2] - OUT}u, {e[3]})'
        return f'{"mem_f" if kind == "f" else "mem_w"}(mem, {e[2]}u, {e[3]})'
    if t == 'in' and e[1] == 'T' and e[2] == 0: return f'{"mem_f" if kind == "f" else "mem_w"}(mem, top, {e[3]})'
    raise No(f'starts from {t}')


def register_lines(after, finals, moving):
    """What puts the registers a way leaves where they are fixed, and what puts junk into the others."""
    ends = []
    for (kind, n, *lane), x in finals:
        if kind == 'f':
            # (a word that is no number goes through as it is)
            ends.append(f'reg_put(r, {n}, {lane[0]}, {after.f(x)});')
        elif x and not isinstance(x[0], str):
            ends.append(f'r.vi[{n}] = static_cast<std::uint16_t>({x[0]} + {x[1]} * static_cast<int>(top) + {x[2]} * static_cast<int>(out) + {x[3]} * static_cast<int>(d.count));')
        else:
            ends.append(f'r.vi[{n}] = static_cast<std::uint16_t>({after.w(x)});')
    return ends, [f'reg_put(r, {k[1]}, {k[2]}, number(0x6BADF00Du));' if k[0] == 'f' else f'r.vi[{k[1]}] = 0x5A5Au;' for k in moving]


def code_of(name, f, finals, moving, turn):
    """One way as the C++ of a block: `return` when the strip was drawn."""
    outer = Writer(fixed_leaf, 'k')
    guard = Writer(fixed_leaf, 'g')
    conditions = []
    for op, values, truth in f.tests:
        a = guard.w(values[0])
        if op == 0x28:
            conditions.append(f'({a} == {guard.w(values[1])}) == {"true" if truth else "false"}')
        else:
            sign = {0x2C: '< 0', 0x2D: '> 0', 0x2E: '<= 0', 0x2F: '>= 0'}[op]
            conditions.append(f'(static_cast<std::int16_t>({a}) {sign}) == {"true" if truth else "false"}')
    for x in f.or_fixed:
        conditions.append(f'!({guard.w(x)} & 0x8000u)')
    tests = ' && '.join(conditions) or 'true'
    lines = []
    set_up = [f'd.t.{n}[{i}] = {outer.f(x)};' for n in 'xyzw' for i, x in enumerate(f.rows[n])]
    set_up.append(f'd.t.cull = {1 if turn else 0}u;')
    moved = lambda e, kind: f'{"vf" if kind == "f" else "vw"}(v, {(e[2] - 1 - f.vertex * f.stride) * 4 + e[3]})'
    inner = Writer(moved, 'e', outer)
    put = [f'w[{i}] = {inner.w(x)};' for i, x in enumerate(f.place)]
    light = f.light
    at = 3
    if light:
        set_up.append('d.t.lit = 1u;')
        for i, (row, colour) in enumerate(zip(light['rows'], light['colours'])):
            set_up += [f'd.t.light[{i}][{k}] = {outer.f(row[k])};' for k in range(3)]
            set_up += [f'd.t.colour[{i}][{k}] = {outer.f(colour[k])};' for k in range(3)]
        set_up += [f'd.t.ambient[{k}] = {outer.f(light["ambient"][k])};' for k in range(3)]
        put += [f'w[{at + i}] = {inner.w(x)};' for i, x in enumerate(light['normal'])]
        at += 3
        if moves(f.colour[3]):
            set_up += ['d.t.tinted = 1u;', 'd.t.alpha = 255u;']
            put.append(f'w[{at}] = 0xFFFFFF00u | gs::strip_alpha({inner.w(f.colour[3])} & 0xFFu);')
            at += 1
        else:
            set_up.append(f'd.t.alpha = gs::strip_alpha({outer.w(f.colour[3])} & 0xFFu);')
    else:
        c = [inner.w(x) for x in f.colour]
        put.append(f'w[{at}] = ({c[0]} & 0xFFu) << 24 | ({c[1]} & 0xFFu) << 16 | ({c[2]} & 0xFFu) << 8 | gs::strip_alpha({c[3]} & 0xFFu);')
        at += 1
    if f.env:
        set_up.append('d.t.env = 1u;')
        set_up += [f'd.env[{i}][{k}] = {outer.f(x)};' for i, row in enumerate(f.env) for k, x in enumerate(row)]
    plain = len(inner.lines)
    s, t = (inner.f(x) for x in f.st)
    texture = inner.lines[plain:]
    first = inner.lines[:plain]
    cut = f'vw(v, {(f.cut[2] - 1 - f.vertex * f.stride) * 4 + f.cut[3]}) & 0x8000u' if f.cut else '0u'
    after = Writer(fixed_leaf, 'a')
    ends = [f'mem_put(mem, {q}u, {l}, {after.w(x)});' for (q, l), x in sorted(f.stores.items())]
    more, junk = register_lines(after, finals, moving)
    ends += more
    junk += [f'for (std::uint32_t i = 0; i < d.count; ++i) mem_put(mem, top + {1 + q}u + i * {f.stride}u, {l}, 0x6BADF00Du);' for q, l in f.scratch]
    tag = [f'mem_put(mem, out + {q}u, {l}, {after.w(x)});' for (q, l), x in sorted(f.head.items())]
    # (`after` reads what the program found: all of it before anything is written)
    lines += ['{'] + ['    ' + x for x in guard.lines] + [f'    if ({tests}) {{']
    body = ['Strip d;', f'd.top = top; d.out = out; d.count = mem_w(mem, top, 3) & 0xFFFFu; d.stride = {f.stride}u; d.tag = {f.tag}u;',
            f'd.each = {at}u; d.checks_top = {"true" if f.calls_top and CALLED else "false"}; d.ends_at = {"kBack" if f.ends_at is None else f"{f.ends_at}u"};']
    body += [f'd.held = {literal(light["held"] if light else 255.0)};'] + outer.lines + set_up + after.lines
    body += ['const auto left_out = [&](const std::uint8_t *v) __attribute__((always_inline)) -> std::uint32_t { return ' + cut + '; };',
             'const auto vertex = [&]<bool kTextured>(const std::uint8_t *v, std::uint32_t *w, float su, float sv) __attribute__((always_inline)) {']
    body += ['    ' + x for x in first + put]
    if not f.env:
        body += ['    if constexpr (kTextured) {'] + ['        ' + x for x in texture] + [f'        w[{at}] = bits({s} * su);', f'        w[{at + 1}] = bits({t} * sv);', '    }']
    body += ['    (void)v, (void)su, (void)sv;', '};',
             'const auto head = [&] {'] + ['    ' + x for x in tag] + ['};', 'const auto after = [&] {'] + ['    ' + x for x in ends] + ['};',
             'const auto junk = [&] {'] + ['    ' + x for x in junk] + ['};', f'if (draw(r, mem, d, kPlace{name}, vertex, left_out, head, after, junk)) return;']
    return lines + ['        ' + x for x in body] + ['    }', '}']


def finals_of(code, entry, f, m):
    """The registers the way leaves: [(register, its value)], a value an expression or (number, times top, out and count);
    and those that depend on the vertices."""
    global TOP, OUT

    def leaves_them(top, out, count):
        global TOP, OUT
        kept = TOP, OUT
        TOP, OUT = top, out if OUT_FROM[0] == 'vi2' else top + OUT_FROM[1] if OUT_FROM[0] == 'top' else OUT
        try:
            r = Run(code, entry, count, f.truths)
            r.run()
        finally:
            TOP, OUT = kept
        return r
    return left_by([leaves_them(TOP, OUT, 8), leaves_them(TOP + 8, OUT, 8), leaves_them(TOP, OUT + 8, 8), leaves_them(TOP, OUT, 16),
                    leaves_them(TOP + 8, OUT + 8, 5)])


def left_by(runs):
    """finals_of for runs at TOP and OUT with 8 vertices, 8 further on each, with 16, and with 5 at both 8 further on; then others
    like the first."""
    base, others = runs[0], runs[1:]
    fixed, moving = [], []
    for n in range(1, 33):
        for l in range(4):
            found = [(m.vf[n][l] if n < 32 else m.acc[l]) for m in (base, *others)]
            if all(x == (mk('r', n, l) if n < 32 else mk('acc0', l)) for x in found):
                continue
            if any(x != found[0] or moves(x) or any(y[0] == 'acc0' for y in leaves(x)) for x in found):
                moving.append(('f', n, l))
            else:
                fixed.append((('f', n, l), found[0]))
    for n in range(1, 15):
        found = [m.vi[n] for m in (base, *others)]
        if all(x == mk('vi', n) for x in found) or CALLED and (n == 1 and found[:3] == [TOP, TOP + 8, TOP] or n == 2 and found[:3] == [OUT, OUT, OUT + 8]):
            continue
        if all(is_int(x) for x in found):
            slopes = [(signed(x - found[0])) / 8 for x in found[1:4]]
            number = found[0] - slopes[0] * TOP - slopes[1] * OUT - slopes[2] * 8
            if all(s == int(s) for s in slopes) and (number + slopes[0] * (TOP + 8) + slopes[1] * (OUT + 8) + slopes[2] * 5 - found[4]) % 65536 == 0 and all(x == found[0] for x in found[5:]):
                fixed.append((('i', n), tuple(int(x) for x in (number, *slopes))))
                continue
        elif all(x == found[0] and not moves(x) for x in found):
            fixed.append((('i', n), found[0]))
            continue
        moving.append(('i', n))
    return fixed, moving


def finds_places(code, entry):
    """Sets CALLED and OUT_FROM (and OUT) to how the program gets its places. False: it does not kick, or from nowhere known."""
    global TOP, OUT, CALLED, OUT_FROM

    def kicked():
        m = Run(code, entry, 8)
        m.run()
        return [e[2] for e in m.events if e[0] == 'kick'], m.calls_top
    first = TOP, OUT
    CALLED, OUT_FROM = True, ('vi2', 0)
    if kicked()[0] == [OUT]:
        return True
    CALLED = False
    at, calls_top = kicked()
    if len(at) != 1 or not is_int(at[0]) or not calls_top:
        return False
    TOP += 8
    moved = kicked()[0]
    TOP = first[0]
    if moved not in ([at[0]], [at[0] + 8]):
        return False
    OUT, OUT_FROM = at[0], ('fixed', at[0]) if moved == at else ('top', at[0] - TOP)
    return not TOP <= OUT < TOP + 40


def strips_of(code, entry):
    """[(form, registers, those of the vertices, turn)] of a program, and why the ways that are not among them are not."""
    taken, left = [], []
    if not finds_places(code, entry):
        return taken, [((), 'kicks no packet of its own')]
    for truths, m in ways(code, entry):
        try:
            f = form_of(code, entry, truths, m)
            turn = try_strips(code, entry, f, 1)
            if turn == -1:
                raise No('leaves out what turns the other way')
            taken.append((f, *finals_of(code, entry, f, m), turn))
        except No as why:
            left.append((truths, str(why)))
    return taken, left


# ---- programs that bend vertices -------------------------------------------------------------------------------------------
class BendRun(Run):
    """A program called with its vertices at VI1, their number in the W before them. Its tests of the vertices go as `turns`
    says, then not taken; a quadword found by a word of a vertex is ('in', 'A?', the word, what is added, lane)."""

    def __init__(self, code, entry, count, turns=(), env=None):
        super().__init__(code, entry, count, (), env)
        self.vi[1] = TOP + 1
        self.turns, self.turned = list(turns), []

    def turn(self, op, values, taken):
        if self.env is not None:
            taken = super().turn(op, values, taken)
        else:
            taken = self.turns.pop(0) if self.turns else False
        self.turned.append(taken)
        return taken

    def rd(self, q, l):
        if is_int(q):
            return super().rd(q, l)
        add = 0
        while q[0] == 'iadd' and is_int(q[2]):
            q, add = q[1], add + q[2]
        return mk('in', 'A?', q, signed(add) & 1023, l)

    def bent(self):
        """The quadwords of the vertices it changes: {quadword from the header: its X, Y and Z}."""
        if any(e[0] in ('store?', 'limit', 'kick', 'ebit') for e in self.events) or self.tests or self.calls_top or \
                [e[2] for e in self.events if e[0] == 'jr'] != [RETURN // 8]:
            raise No('does more than change its vertices')
        found = {}
        for (q, l), v in self.mem.items():
            if v != self.initial(q, l):
                found.setdefault(q - TOP, {})[l] = v
        if any(set(v) != {0, 1, 2} or not 0 < q < 300 for q, v in found.items()):
            raise No('changes more than places and normals')
        return {q: [v[l] for l in range(3)] for q, v in found.items()}


def products(e):
    """e as a sum of products of atoms: {the atoms, sorted by name: how often}."""
    t = e[0]
    if t == 'in':
        return {(e,): 1.0}
    if t == 'k':
        return {(): e[1]}
    if t not in ('add', 'sub', 'mul', 'neg'):
        raise No(f'bends with {t}')
    a, b = products(e[1]), products(e[2]) if len(e) > 2 else {}
    r = {}
    if t == 'mul':
        pairs = [(tuple(sorted(x + y, key=repr)), m * n) for x, m in a.items() for y, n in b.items()]
    else:
        pairs = [(x, -m if t == 'neg' else m) for x, m in a.items()] + [(y, -n if t == 'sub' else n) for y, n in b.items()]
    for k, n in pairs:
        r[k] = r.get(k, 0.0) + n
    if len(r) > 64:
        raise No('bends with too many numbers')
    return r


def joints_of(lanes):
    """What X, Y and Z are made of: (the quadword that is bent, whether it is a place, {joint's word: (weight's word, its first
    quadword less the word)}). A place has a fourth column, times the weight alone."""
    columns = {}
    for l, e in enumerate(lanes):
        for atoms, n in products(e).items():
            far = [x for x in atoms if x[1] == 'A?']
            near = [x for x in atoms if x[1] == 'T']
            if n != 1.0 or len(far) != 1 or len(near) not in (1, 2) or len(far) + len(near) != len(atoms) or far[0][4] != l or \
                    far[0][2][0] != 'lo16' or far[0][2][1][:2] != ('in', 'T'):
                raise No('is not a sum of weights, matrices and a place')
            columns.setdefault(far[0][2][1], {}).setdefault(far[0][3], {})[l] = near
    sources, joints, sizes = set(), {}, set()
    for joint, by in columns.items():
        base = min(by)
        sizes.add(len(by))
        if sorted(by) != list(range(base, base + len(by))) or any(set(c) != {0, 1, 2} for c in by.values()):
            raise No('has matrices of another form')
        both = set.intersection(*(set(near) for c in by.values() for near in c.values()))
        if len(both) != 1:
            raise No('has no one weight for a joint')
        weight, = both
        for add, c in by.items():
            for near in c.values():
                rest = [x for x in near if x != weight]
                if add - base == 3 and not rest:
                    continue
                if add - base == 3 or len(rest) != 1 or rest[0][3] != add - base:
                    raise No('has matrices of another form')
                sources.add(rest[0][2])
        joints[joint] = weight, base
    if len(sources) != 1 or sizes not in ({3}, {4}):
        raise No('bends more than one thing at once')
    return sources.pop(), sizes == {4}, joints


class Bend:
    """What is told of a program: wii/gs/vu_bend.hpp's Bend, and its registers."""


def bend_of(code, entry):
    """A program that bends vertices in place, or No."""
    f = Bend()
    f.trace, by_joints, todo = set(), {}, [()]
    while todo:  # every way one vertex can go
        turns = todo.pop()
        m = BendRun(code, entry, 1, turns)
        m.run()
        f.trace |= set(m.trace)
        found = {q: joints_of(v) for q, v in m.bent().items()}
        if not found or len(m.turned) > 8 or len({tuple(sorted(j.items())) for _, _, j in found.values()}) != 1:
            raise No('bends nothing, or not all by the same joints')
        joints = next(iter(found.values()))[2]
        if len(joints) in by_joints:
            raise No('has two ways for as many joints')
        by_joints[len(joints)] = joints, m.turned, found
        todo += [(*m.turned[:i], not m.turned[i]) for i in range(len(turns), len(m.turned))]
    f.joints = max(by_joints)
    if sorted(by_joints) != list(range(1, f.joints + 1)) or f.joints > 4:
        raise No('does not take its joints one by one')
    order = []
    for n in range(1, f.joints + 1):
        new = [x for x in by_joints[n][0].items() if x not in order]
        if len(new) != 1 or len(by_joints[n][0]) != n:
            raise No('does not take its joints one by one')
        order += new
    full, found = by_joints[f.joints][1], by_joints[f.joints][2]

    def places(found, first):
        kinds = {is_place: (q, source) for q, (source, is_place, _) in found.items()}
        if True not in kinds or len(kinds) != len(found):
            raise No('bends no place, or several')
        return kinds
    kinds = places(found, 1)
    f.to, f.place = (x - 1 for x in kinds[True])
    f.normal_to, f.normal = (x - 1 for x in kinds[False]) if False in kinds else (None, None)
    if len({base for _, (_, base) in order}) != 1:
        raise No('has matrices in several places')
    f.base = order[0][1][1]
    record = min(x[2] for joint, (weight, _) in order for x in (joint, weight))
    f.weights = record
    f.weight = [(weight[2] - record) * 4 + weight[3] for _, (weight, _) in order]
    f.index = [(joint[2] - record) * 4 + joint[3] for joint, _ in order]
    # how far on the next vertex is
    m = BendRun(code, entry, 2, full * 2)
    m.run()
    both = {q: joints_of(v) for q, v in m.bent().items()}
    second = {q: v for q, v in both.items() if q not in found}
    if len(second) != len(found):
        raise No('does not go on by whole vertices')
    f.stride = places(second, 1)[True][0] - kinds[True][0]
    f.pace = min(x[2] for joint, (weight, _) in next(iter(second.values()))[2].items() for x in (joint, weight)) - record
    used = [x for x in (f.to, f.place, f.normal, f.normal_to) if x is not None]
    if f.stride <= max(used) or min(used) < 0 or f.pace * 4 <= max(f.weight + f.index) or (f.stride + f.pace) * 16 >= 2048:
        raise No('has vertices that lie in one another')
    for seed in range(24):
        try_bend(code, entry, f, seed)
    f.finals, f.moving = bend_finals(code, entry, f, [by_joints[n][1] for n in range(1, f.joints + 1)])
    return f


def try_bend(code, entry, f, seed):
    """Random vertices through the program and through what bend_one() (wii/gs/vu_bend.hpp) does: the same numbers."""
    rng = random.Random(seed)
    count = (1, 2, 3, 5)[seed % 4]
    floats = {}
    word = lambda first, w: mk('in', 'T', first + w // 4, w % 4)
    for v in range(count):
        for w in f.weight:
            floats[word(f.weights + v * f.pace, w)] = rng.choice((0.0, 1.0, rng.uniform(0.01, 1), rng.uniform(-1, -0.01)))
        for l in range(3):  # (a place at the origin has weights too)
            floats[mk('in', 'T', 1 + v * f.stride + f.place, l)] = 0.0 if rng.random() < 0.3 else rng.uniform(-50, 50)
    env = Env(floats, {}, lambda: rng.uniform(-2, 2))
    m = BendRun(code, entry, count, (), env)
    m.run()
    f.trace |= set(m.trace)
    got = m.bent()
    for v in range(count):
        first = 1 + v * f.stride
        for source, to, last in ((f.place, f.to, 4), (f.normal, f.normal_to, 3)):
            if source is None:
                continue
            want = [0.0] * 3
            for j, (w, i) in enumerate(zip(f.weight, f.index)):
                much = env.number(word(f.weights + v * f.pace, w))
                if j and much == 0.0:
                    break
                for l in range(3):
                    for c in range(last):
                        cell = mk('in', 'A?', mk('lo16', word(f.weights + v * f.pace, i)), (f.base + c) & 1023, l)
                        want[l] += env.number(cell) * much * (1.0 if c == 3 else env.number(mk('in', 'T', first + source, c)))
            have = got.pop(first + to, None) or [mk('in', 'T', first + to, l) for l in range(3)]
            if any(abs(env.number(a) - b) > 1e-9 * max(1.0, abs(b)) for a, b in zip(have, want)):
                raise No('bends its vertices some other way')
    if got:
        raise No('changes more than its vertices')


def bend_finals(code, entry, f, turns):
    global TOP

    def leaves_them(top, count, turns):
        global TOP
        kept, TOP = TOP, top
        try:
            r = BendRun(code, entry, count, turns)
            r.run()
        finally:
            TOP = kept
        return r
    full = turns[-1]
    return left_by([leaves_them(TOP, 8, full * 8), leaves_them(TOP + 8, 8, full * 8), leaves_them(TOP, 8, full * 8), leaves_them(TOP, 16, full * 16),
                    leaves_them(TOP + 8, 5, full * 5), *(leaves_them(TOP, 8, t * 8) for t in turns[:-1])])


def bend_code(key, entry, code, f):
    """The C++ of a program that bends vertices, and its row of the table."""
    after = Writer(fixed_leaf, 'a')
    ends, junk = register_lines(after, f.finals, f.moving)
    four = lambda words: '{' + ', '.join(f'{x}u' for x in (words + [0] * 4)[:4]) + '}'
    or_none = lambda x: 'kBack' if x is None else f'{x}u'
    ranges = spans(f.trace, 4)
    lines = [f'constexpr Place kPlace{key}_bend = {{"{key}", "bend", {{{f.to * 4}u, {f.to * 4 + 1}u, {f.to * 4 + 2}u}}}};',
             f'constexpr Bend kBend{key} = {{.stride = {f.stride}u, .pace = {f.pace}u, .place = {f.place}u, .normal = {or_none(f.normal)}, .to = {f.to}u, '
             f'.normal_to = {or_none(f.normal_to)}, .weights = {f.weights}u, .joints = {f.joints}u, .weight = {four(f.weight)}, .index = {four(f.index)}, .base = {f.base}u}};',
             f'void strip_{key}(Vu0Regs &r, std::uint8_t *mem) {{', '    const ps2::vu::ProgramFn translated = ps2::vu::native_fallback();',
             '    enter(r);', '    struct { Word count; } d;', '    const Word top = r.vi[1] - 1u, out = 0u;', '    (void)out;',
             '    d.count = mem_w(mem, top, 3) & 0xFFFFu;', *('    ' + x for x in after.lines),
             '    const auto after = [&] {', *('        ' + x for x in ends), '    };', '    const auto junk = [&] {', *('        ' + x for x in junk), '    };',
             f'    if (r.vi[1] != 0u && bend<kBend{key}>(r, mem, top, d.count, kPlace{key}_bend, after, junk)) return;', '    translated(r, mem);', '}']
    row = f'    {{0x{entry:04X}u, 0x{body_hash(code, ranges):08X}u, {{' + ', '.join(f'{{0x{p:04X}u, 0x{n:X}u}}' for p, n in ranges) + f'}}, strip_{key}}},'
    return lines, [row]


def program(job):
    """A program's code (its lines, its row of the table) and what there is to say of it."""
    global TOP, OUT
    TOP, OUT = 400, 700
    key, entry, code, keep = job
    taken, left = strips_of(code, entry)
    said = f'{key} {entry:04X}: {len(taken)} ways taken' + ''.join(f'\n    left: {why} ({"".join("ft"[t] for t in truths) or "-"})' for truths, why in left)
    pcs, blocks, places = set(), [], []
    for f, finals, moving, turn in taken:
        way = ''.join('ft'[t] for t in f.truths) or '-'
        if keep is not None and f'{key} {way}' not in keep:
            continue
        name = f'{key}_{len(places)}'
        try:
            block = code_of(name, f, finals, moving, turn)
        except No as why:
            said += f'\n    left: {why}'
            continue
        blocks += block
        pcs |= f.trace
        places.append(f'constexpr Place kPlace{name} = {{"{key}", "{way}", {{' + ', '.join(f'{(x[2] - 1 - f.vertex * f.stride) * 4 + x[3]}u' for x in f.place) + '}};')
    if not places:
        # (one that kicks nothing may bend the vertices another one draws)
        TOP, OUT = 400, 700
        try:
            if taken or keep is not None and f'{key} bend' not in keep:
                return [], [], said
            lines, row = bend_code(key, entry, code, bend_of(code, entry))
            return lines, row, f'{key} {entry:04X}: bends vertices'
        except No as why:
            return [], [], said + f'\n    bends nothing: {why}'
    ranges = spans(pcs, 4)
    lines = places + [f'void strip_{key}(Vu0Regs &r, std::uint8_t *mem) {{', '    const ps2::vu::ProgramFn translated = ps2::vu::native_fallback();',
                      '    enter(r);', '    const std::uint32_t top = ' + ('r.vi[1], out = r.vi[2];' if CALLED else 'ps2::vu::top(), out = ' + (f'top + {OUT_FROM[1]}u;' if OUT_FROM[0] == 'top' else f'{OUT}u;'))] + ['    ' + x for x in blocks] + ['    translated(r, mem);', '}']
    row = f'    {{0x{entry:04X}u, 0x{body_hash(code, ranges):08X}u, {{' + ', '.join(f'{{0x{p:04X}u, 0x{n:X}u}}' for p, n in ranges) + f'}}, strip_{key}}},'
    return lines, [row], said


HEAD = '''// Made by wii/tools/vu_strips.py from the game's vector programs: strips whose vertices GX moves and lights.
#include "gs/vu_bend.hpp"

namespace gen {
namespace {
using namespace ps2wii::strips;
using ps2::Vu0Regs;
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('programs', type=Path)
    ap.add_argument('out', type=Path)
    ap.add_argument('--leave', type=Path, help='programs to leave as they are: a key a line')
    ap.add_argument('--keep', type=Path, help='the only ways to take ("<key> <way>" a line): those a run was seen to go')
    ap.add_argument('--jobs', type=int, help='programs looked at at once (as many as there are processors)')
    ap.add_argument('--list', action='store_true', help='say of every program why it is left')
    a = ap.parse_args()
    leave = set(a.leave.read_text().split()) if a.leave and a.leave.exists() else set()
    keep = {' '.join(line.split()[:2]) for line in a.keep.read_text().splitlines()} if a.keep else None
    images = []
    for path in sorted(a.programs.glob('*.bin')):
        m = re.fullmatch(r'([0-9A-F]{16})_([0-9A-F]{4})', path.stem)
        code = path.read_bytes()
        if m and len(code) == 16384:
            images.append((m.group(1), int(m.group(2), 16), code))
    work = [(key, entry, code, keep) for key, entry, code in images if key not in leave]
    functions, table = [], []
    with concurrent.futures.ProcessPoolExecutor(a.jobs) as pool:
        for lines, row, said in pool.map(program, work):
            functions += lines
            table += row
            if a.list:
                print(said)
    if table:
        text = HEAD + '\n'.join(functions) + '\nconst ps2::vu::NativeBody kStrips[] = {\n' + '\n'.join(table) + '\n};\n}\n}\n\n' + \
            f'void register_generated_strips() {{ ps2wii::strips::add(gen::kStrips, {len(table)}u); }}\n'
        if not a.out.exists() or a.out.read_text() != text:
            a.out.write_text(text)
    else:
        a.out.unlink(missing_ok=True)
    print(f'vu_strips.py: {len(table)} of {len(images)} vector programs draw strips that GX can move itself, or bend vertices')
    return 0


if __name__ == '__main__':
    sys.exit(main())
