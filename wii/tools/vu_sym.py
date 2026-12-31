#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Runs vector unit micro code symbolically: what a program computes, as expressions of what it reads.

  vu_sym.py <image.bin> [--entry 0x2800] [--select 47.z=1 ...] [--all]

The control (integer registers, branches, addresses) is run with numbers, the floating-point data as expressions
(hash-consed tuples). Pairs execute as the unit does them (both halves read before either writes; I from the pair
before); a read of a VF register waits for an FMAC result (latency 4); Q, P and the MAC and clip flags take their
new values only after their latencies (DIV 7, RSQRT 13, the EFU's per operation, flags 4), so a software-pipelined
loop reads what the unit would. A branch on a value that is an expression is taken as if the value were zero
(nothing clipped, nothing culled) and noted.

A program of the usual form (a header quadword at VI1 = top with the count in its w, vertices after it, a packet
written at VI2 = out and kicked) is run for a strip of `count` vertices; the packet is grouped into vertices and a
middle vertex's words are printed as canonical expressions: v+0.qk.lane = quadword k of that vertex, M<n>.lane =
fixed quadword n (or a caller's name for it), R<n>.lane = a VF register as the program found it, PKT<n> = the packet's
quadwords as the program found them. Sums and products are flattened and sorted, so register allocation and
instruction order do not show; Name<k>[u].lane(+) is the row `lane` of the matrix in Name<k>..Name<k+2> (+ Name<k+3>)
times the vector u. Selectors: words of fixed quadwords the program branches on (--all explores them).

As a library: Strip(top, out, count, fixed, names).paths(code, entry) -> summaries of every path (wii/games/
tekken5/tools/shader_kinds.py uses it).
"""
import math
import re
import struct
import sys

LANES = 'xyzw'

# ---- expressions (hash-consed tuples) ----------------------------------------------------------------------------
_pool = {}
def mk(*t):
    return _pool.setdefault(t, t)
def K(v):
    return mk('k', float(v))
K0, K1 = K(0.0), K(1.0)
def isk(e):
    return isinstance(e, tuple) and e[0] == 'k'

def add(a, b):
    if a == K0: return b
    if b == K0: return a
    if isk(a) and isk(b): return K(a[1] + b[1])
    return mk('add', a, b)
def sub(a, b):
    if b == K0: return a
    if isk(a) and isk(b): return K(a[1] - b[1])
    if a == K0: return mk('neg', b)
    return mk('sub', a, b)
def mul(a, b):
    if a == K1: return b
    if b == K1: return a
    if a == K0 or b == K0: return K0
    if isk(a) and isk(b): return K(a[1] * b[1])
    return mk('mul', a, b)
def fmax(a, b):
    if isk(a) and isk(b): return K(max(a[1], b[1]))
    if a == b: return a
    return mk('max', a, b)
def fmin(a, b):
    if isk(a) and isk(b): return K(min(a[1], b[1]))
    if a == b: return a
    return mk('min', a, b)
def fn(name, *a):
    if all(isk(x) for x in a):
        v = [x[1] for x in a]
        try:
            if name == 'div': return K(v[0] / v[1])
            if name == 'sqrt': return K(math.sqrt(abs(v[0])))
            if name == 'rsqrt': return K(v[0] / math.sqrt(abs(v[1])))
            if name == 'abs': return K(abs(v[0]))
        except Exception:
            pass
    return mk(name, *a)

def is_int(v):
    return isinstance(v, int)

# ---- decoding -----------------------------------------------------------------------------------------------------
def s11(v):
    v &= 0x7FF
    return v - 0x800 if v & 0x400 else v

def dest_lanes(d):
    return [i for i in range(4) if d & (8 >> i)]

class Halt(Exception):
    pass

class Machine:
    def __init__(self, code, entry, top=400, out=700, count=6, ints=None, vi_init=None, max_pairs=30000):
        self.code = code
        self.entry = entry
        self.top, self.out, self.count = top, out, count
        self.ints = dict(ints or {})          # (quadword, lane) -> concrete int in the memory at start
        self.vf = [[mk('r', n, l) for l in range(4)] for n in range(32)]
        self.vf[0] = [K0, K0, K0, K1]
        self.acc = [mk('acc0', l) for l in range(4)]
        self.vi = [mk('vi', n) for n in range(16)]
        self.vi[0] = 0
        self.vi[1] = top
        self.vi[2] = out
        self.vi[15] = 0x0080 // 8
        for k, v in (vi_init or {}).items():
            self.vi[k] = v
        self.I = mk('I0')
        self.Q = mk('Q0'); self.qpend = None   # (ready, value)
        self.P = mk('P0'); self.ppend = None
        self.ready = [0] * 32
        self.cycle = 0
        self.mac = []    # (ready, vector of exprs, dest lanes)
        self.clip = []   # (ready, ('clipent', xyz exprs, w expr, pc))
        self.clip_set = None
        self.mem = {}    # (qw, lane) -> value
        self.events = [] # ('store', pc, qw, lane, value) / ('kick', pc, addr) / ('branch', pc, cond, taken) ...
        self.max_pairs = max_pairs
        self.trace = []

    # memory
    def initial(self, q, l):
        t = self.top
        if (q, l) in self.ints:
            return self.ints[(q, l)]
        if q == t and l == 3:
            return self.count
        if t <= q < t + 300:
            return mk('in', 'T', q - t, l)
        return mk('in', 'M', q, l)
    def rd(self, q, l):
        if not is_int(q):
            return mk('in', 'A?', q, l)
        q &= 1023
        if (q, l) in self.mem:
            return self.mem[(q, l)]
        return self.initial(q, l)
    def wr(self, pc, q, l, v):
        if not is_int(q):
            self.events.append(('store?', pc, q, l, v))
            return
        q &= 1023
        self.mem[(q, l)] = v
        self.events.append(('store', pc, q, l, v))

    def as_int(self, v):
        if is_int(v): return v & 0xFFFF
        if isk(v):
            b = struct.unpack('<I', struct.pack('<f', v[1]))[0]
            return b & 0xFFFF
        if isinstance(v, tuple) and v[0] == 'bits': return v[1] & 0xFFFF
        return mk('lo16', v)
    def as_float(self, v):
        if is_int(v): return mk('bits', v)
        return v

    # timing helpers
    def need(self, regs):
        for r in regs:
            if r and self.ready[r] > self.cycle:
                self.cycle = self.ready[r]
    def qval(self):
        if self.qpend and self.cycle >= self.qpend[0]:
            self.Q = self.qpend[1]; self.qpend = None
        return self.Q
    def pval(self):
        if self.ppend and self.cycle >= self.ppend[0]:
            self.P = self.ppend[1]; self.ppend = None
        return self.P
    def macval(self):
        cur = None
        for r, v, ln in self.mac:
            if r <= self.cycle: cur = (v, ln)
        return cur
    def clipval(self):
        ent = [v for r, v in self.clip if r <= self.cycle]
        return tuple(ent[-4:])

    def run(self):
        pc = self.entry
        pending_jump = None   # (target) after the delay slot
        end_after = False
        pairs = 0
        while True:
            pairs += 1
            if pairs > self.max_pairs:
                self.events.append(('limit', pc))
                return
            lo, hi = struct.unpack_from('<II', self.code, pc)
            self.cycle += 1
            next_jump = None
            self.trace.append(pc)
            # ---- reads and computations of both halves (pair semantics) ----
            uw = self.upper(hi, pc)
            if hi & 0x80000000:
                lw = ('loi', lo)
            else:
                lw = self.lower(lo, pc)
            # apply upper writes
            if uw:
                for kind, reg, lanes, vals in uw:
                    if kind == 'vf':
                        for l in lanes:
                            if reg: self.vf[reg][l] = vals[l]
                        if reg: self.ready[reg] = self.cycle + 4
                    elif kind == 'acc':
                        for l in lanes: self.acc[l] = vals[l]
            # apply lower writes
            if lw:
                k = lw[0]
                if k == 'loi':
                    f = struct.unpack('<f', struct.pack('<I', lw[1]))[0]
                    self.I = K(f)
                elif k == 'vf':
                    _, reg, lanes, vals = lw
                    for l in lanes:
                        if reg: self.vf[reg][l] = vals[l]
                elif k == 'vi':
                    _, reg, val = lw
                    if reg: self.vi[reg] = val & 0xFFFF if is_int(val) else val
                elif k == 'multi':
                    for w in lw[1]:
                        if w[0] == 'vi' and w[1]: self.vi[w[1]] = w[2] & 0xFFFF if is_int(w[2]) else w[2]
                        if w[0] == 'vf':
                            for l in w[2]:
                                if w[1]: self.vf[w[1]][l] = w[3][l]
                elif k == 'jump':
                    next_jump = lw[1]
                    if len(lw) > 2 and lw[2] is not None and lw[2][1]:
                        self.vi[lw[2][1]] = lw[2][2]
                elif k == 'stop':
                    self.events.append(('jr', pc, lw[1]))
                    next_jump = 'stop'
            if pending_jump is not None:
                if pending_jump == 'stop' or end_after:
                    return
                pc = pending_jump
                pending_jump = None
            else:
                if end_after:
                    return
                pc = (pc + 8) & 16383
            if next_jump is not None:
                pending_jump = next_jump
            if hi & 0x40000000:
                end_after = True
                self.events.append(('ebit', pc))

    # ---- upper ----
    def upper(self, w, pc):
        op = w & 0x3F
        d, ft, fs, fd = (w >> 21) & 15, (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
        lanes = dest_lanes(d)
        bc = w & 3
        vf = self.vf
        def bcast(r, i): return [vf[r][i]] * 4
        def vec(r): return list(vf[r])
        def setmac(vals, ln):
            self.mac.append((self.cycle + 4, tuple(vals), tuple(ln)))
        def three(a, b, f): return [f(a[i], b[i]) for i in range(4)]
        if op < 0x1C:
            kind = op >> 2
            self.need([fs, ft])
            a, b = vec(fs), bcast(ft, bc)
            if kind == 0: r = three(a, b, add)
            elif kind == 1: r = three(a, b, sub)
            elif kind == 2: r = [add(self.acc[i], mul(a[i], b[i])) for i in range(4)]
            elif kind == 3: r = [sub(self.acc[i], mul(a[i], b[i])) for i in range(4)]
            elif kind == 4: r = three(a, b, fmax)
            elif kind == 5: r = three(a, b, fmin)
            else: r = three(a, b, mul)
            if kind not in (4, 5): setmac(r, lanes)
            return [('vf', fd, lanes, r)]
        if op < 0x28:
            self.need([fs])
            a = vec(fs)
            q_or_i = self.qval() if op in (0x1C, 0x20, 0x21, 0x24, 0x25) else self.I
            b = [q_or_i] * 4
            name = {0x1C: 'mul', 0x1D: 'max', 0x1E: 'mul', 0x1F: 'min', 0x20: 'add', 0x21: 'madd', 0x22: 'add', 0x23: 'madd',
                    0x24: 'sub', 0x25: 'msub', 0x26: 'sub', 0x27: 'msub'}[op]
            r = self.arith(name, a, b)
            if name not in ('max', 'min'): setmac(r, lanes)
            return [('vf', fd, lanes, r)]
        if op < 0x3C:
            if op == 0x2E:  # OPMSUB
                self.need([fs, ft])
                a, b = vec(fs), vec(ft)
                r = [sub(self.acc[0], mul(a[1], b[2])), sub(self.acc[1], mul(a[2], b[0])), sub(self.acc[2], mul(a[0], b[1])), K0]
                setmac(r, [0, 1, 2])
                return [('vf', fd, [0, 1, 2], r)]
            name = {0x28: 'add', 0x29: 'madd', 0x2A: 'mul', 0x2B: 'max', 0x2C: 'sub', 0x2D: 'msub', 0x2F: 'min'}.get(op)
            if not name: return None
            self.need([fs, ft])
            r = self.arith(name, vec(fs), vec(ft))
            if name not in ('max', 'min'): setmac(r, lanes)
            return [('vf', fd, lanes, r)]
        ix = ((w >> 4) & 0x7C) | (w & 3)
        if ix < 0x10:
            kind = ix >> 2; bc = ix & 3
            self.need([fs, ft])
            name = ('add', 'sub', 'madd', 'msub')[kind]
            r = self.arith(name, vec(fs), bcast(ft, bc))
            setmac(r, lanes)
            return [('acc', 0, lanes, r)]
        if 0x10 <= ix <= 0x17:
            self.need([fs])
            n = (0, 4, 12, 15)[ix & 3]
            f = 'itof' if ix < 0x14 else 'ftoi'
            r = [mk(f, n, x) for x in vec(fs)]
            return [('vf', ft, lanes, r)]
        if 0x18 <= ix <= 0x1B:
            self.need([fs, ft])
            r = self.arith('mul', vec(fs), bcast(ft, ix & 3))
            setmac(r, lanes)
            return [('acc', 0, lanes, r)]
        if ix == 0x1D:
            self.need([fs])
            return [('vf', ft, lanes, [fn('abs', x) for x in vec(fs)])]
        if ix == 0x1F:  # CLIP
            self.need([fs, ft])
            ent = ('clipent', tuple(vf[fs][:3]), vf[ft][3], pc)
            self.clip.append((self.cycle + 4, ent))
            return None
        if ix in (0x1C, 0x1E, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27):
            self.need([fs])
            qi = self.qval() if ix in (0x1C, 0x20, 0x21, 0x24, 0x25) else self.I
            name = {0x1C: 'mul', 0x1E: 'mul', 0x20: 'add', 0x21: 'madd', 0x22: 'add', 0x23: 'madd', 0x24: 'sub', 0x25: 'msub', 0x26: 'sub', 0x27: 'msub'}[ix]
            r = self.arith(name, vec(fs), [qi] * 4)
            setmac(r, lanes)
            return [('acc', 0, lanes, r)]
        if ix in (0x28, 0x29, 0x2A, 0x2C, 0x2D):
            self.need([fs, ft])
            name = {0x28: 'add', 0x29: 'madd', 0x2A: 'mul', 0x2C: 'sub', 0x2D: 'msub'}[ix]
            r = self.arith(name, vec(fs), vec(ft))
            setmac(r, lanes)
            return [('acc', 0, lanes, r)]
        if ix == 0x2E:  # OPMULA
            self.need([fs, ft])
            a, b = vec(fs), vec(ft)
            r = [mul(a[1], b[2]), mul(a[2], b[0]), mul(a[0], b[1]), K0]
            setmac(r, [0, 1, 2])
            return [('acc', 0, [0, 1, 2], r)]
        return None  # NOP

    def arith(self, name, a, b):
        if name == 'add': return [add(a[i], b[i]) for i in range(4)]
        if name == 'sub': return [sub(a[i], b[i]) for i in range(4)]
        if name == 'mul': return [mul(a[i], b[i]) for i in range(4)]
        if name == 'max': return [fmax(a[i], b[i]) for i in range(4)]
        if name == 'min': return [fmin(a[i], b[i]) for i in range(4)]
        if name == 'madd': return [add(self.acc[i], mul(a[i], b[i])) for i in range(4)]
        if name == 'msub': return [sub(self.acc[i], mul(a[i], b[i])) for i in range(4)]
        raise ValueError(name)

    # ---- lower ----
    def lower(self, w, pc):
        op = w >> 25
        d, ft, fs, fd = (w >> 21) & 15, (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
        it, is_, id_ = ft & 15, fs & 15, fd & 15
        lanes = dest_lanes(d)
        imm11 = s11(w)
        target = (pc + 8 + imm11 * 8) & 0x3FFF
        imm15 = ((w >> 10) & 0x7800) | (w & 0x7FF)
        vi = self.vi
        def addr(base, off):
            b = vi[base]
            return (b + off) & 0xFFFF if is_int(b) else mk('iadd', b, off)
        if w == 0x8000033C:
            return None
        if op == 0x00:  # LQ
            a = addr(is_, imm11)
            return ('vf', ft, lanes, [self.as_float(self.rd(a, l)) if l in lanes else None for l in range(4)])
        if op == 0x01:  # SQ
            self.need([fs])
            a = addr(it, imm11)
            for l in lanes: self.wr(pc, a, l, self.vf[fs][l])
            return None
        if op == 0x04:  # ILW
            a = addr(is_, imm11)
            return ('vi', it, self.as_int(self.rd(a, lanes[0])))
        if op == 0x05:  # ISW
            a = addr(is_, imm11)
            for l in lanes: self.wr(pc, a, l, vi[it])
            return None
        if op == 0x08:
            return ('vi', it, (vi[is_] + imm15) if is_int(vi[is_]) else mk('iadd', vi[is_], imm15))
        if op == 0x09:
            return ('vi', it, (vi[is_] - imm15) if is_int(vi[is_]) else mk('iadd', vi[is_], -imm15))
        if op == 0x10:  # FCEQ
            return ('vi', 1, mk('fceq', w & 0xFFFFFF, self.clipval()))
        if op == 0x11:  # FCSET
            self.clip.append((self.cycle, ('clipset', w & 0xFFFFFF)))
            return None
        if op == 0x12:  # FCAND
            cv = self.clipval()
            return ('vi', 1, mk('fcand', w & 0xFFFFFF, cv))
        if op == 0x13:
            return ('vi', 1, mk('fcor', w & 0xFFFFFF, self.clipval()))
        if op in (0x14, 0x15, 0x16, 0x17):
            imm = ((w >> 10) & 0x800) | (w & 0x7FF)
            return ('vi', it, mk('fs', op, imm))
        if op in (0x18, 0x1A, 0x1B):  # FMEQ FMAND FMOR
            m = self.macval()
            return ('vi', it, mk({0x18: 'fmeq', 0x1A: 'fmand', 0x1B: 'fmor'}[op], vi[is_], m))
        if op == 0x1C:
            return ('vi', it, mk('fcget', self.clipval()))
        if op == 0x20:
            return ('jump', target)
        if op == 0x21:
            return ('jump', target, ('vi', it, (pc + 16) // 8))
        if op == 0x24:
            t = vi[is_]
            if is_int(t):
                if is_ == 15 and t == 0x0080 // 8:
                    return ('stop', t)
                return ('jump', (t * 8) & 16383)
            return ('stop', t)
        if op == 0x25:
            t = vi[is_]
            if is_int(t):
                return ('jump', (t * 8) & 16383, ('vi', it, (pc + 16) // 8))
            return ('stop', t)
        if 0x28 <= op <= 0x2F and op not in (0x2A, 0x2B):
            a = vi[is_]; b = vi[it]
            if op in (0x28, 0x29):
                if is_int(a) and is_int(b):
                    c = (a & 0xFFFF) == (b & 0xFFFF)
                    taken = c if op == 0x28 else not c
                    sym = None
                else:
                    sym = (a, b)
                    taken = (op == 0x28)   # a symbolic value is taken as equal (zero flags: nothing set)
                    if is_int(a) and is_int(b): pass
            else:
                if is_int(a):
                    v = a - 0x10000 if a & 0x8000 else a
                    taken = {0x2C: v < 0, 0x2D: v > 0, 0x2E: v <= 0, 0x2F: v >= 0}[op]
                    sym = None
                else:
                    sym = (a,)
                    taken = op in (0x2E, 0x2F)  # taken as zero
            if sym is not None:
                self.events.append(('branch?', pc, op, sym, taken, target))
            return ('jump', target) if taken else None
        if op == 0x40:
            f = w & 0x3F
            def iop(name, a, b):
                if is_int(a) and is_int(b):
                    return {'add': a + b, 'sub': a - b, 'and': a & b, 'or': a | b}[name] & 0xFFFF
                if name == 'or' and a == 0: return b
                if name == 'or' and b == 0: return a
                if name == 'and' and (a == 0 or b == 0): return 0
                if name == 'add' and b == 0: return a
                if name == 'add' and a == 0: return b
                return mk('i' + name, a, b)
            if f == 0x30: return ('vi', id_, iop('add', vi[is_], vi[it]))
            if f == 0x31: return ('vi', id_, iop('sub', vi[is_], vi[it]))
            if f == 0x32:
                imm5 = fd - 32 if fd & 16 else fd
                return ('vi', it, iop('add', vi[is_], imm5 & 0xFFFF) if is_int(vi[is_]) else mk('iadd', vi[is_], imm5))
            if f == 0x34: return ('vi', id_, iop('and', vi[is_], vi[it]))
            if f == 0x35: return ('vi', id_, iop('or', vi[is_], vi[it]))
            if f >= 0x3C:
                ix = ((w >> 4) & 0x7C) | (w & 3)
                fsf, ftf = (w >> 21) & 3, (w >> 23) & 3
                if ix == 0x30:  # MOVE
                    self.need([fs])
                    return ('vf', ft, lanes, list(self.vf[fs]))
                if ix == 0x31:  # MR32
                    self.need([fs])
                    s = self.vf[fs]
                    return ('vf', ft, lanes, [s[1], s[2], s[3], s[0]])
                if ix == 0x34:  # LQI
                    a = vi[is_]
                    vals = [self.as_float(self.rd(a, l)) if l in lanes else None for l in range(4)]
                    return ('multi', [('vf', ft, lanes, vals), ('vi', is_, (a + 1) if is_int(a) else mk('iadd', a, 1))])
                if ix == 0x35:  # SQI
                    self.need([fs])
                    a = vi[it]
                    for l in lanes: self.wr(pc, a, l, self.vf[fs][l])
                    return ('vi', it, (a + 1) if is_int(a) else mk('iadd', a, 1))
                if ix == 0x36:  # LQD
                    a = (vi[is_] - 1) if is_int(vi[is_]) else mk('iadd', vi[is_], -1)
                    vals = [self.as_float(self.rd(a, l)) if l in lanes else None for l in range(4)]
                    return ('multi', [('vf', ft, lanes, vals), ('vi', is_, a)])
                if ix == 0x37:  # SQD
                    self.need([fs])
                    a = (vi[it] - 1) if is_int(vi[it]) else mk('iadd', vi[it], -1)
                    for l in lanes: self.wr(pc, a, l, self.vf[fs][l])
                    return ('vi', it, a)
                if ix in (0x38, 0x39, 0x3A):
                    self.need([fs, ft])
                    if self.qpend:
                        self.cycle = max(self.cycle, self.qpend[0])
                        self.Q = self.qpend[1]; self.qpend = None
                    if ix == 0x38: v, lat = fn('div', self.vf[fs][fsf], self.vf[ft][ftf]), 7
                    elif ix == 0x39: v, lat = fn('sqrt', self.vf[ft][ftf]), 7
                    else: v, lat = fn('rsqrt', self.vf[fs][fsf], self.vf[ft][ftf]), 13
                    self.qpend = (self.cycle + lat, v)
                    return None
                if ix == 0x3B:  # WAITQ
                    if self.qpend:
                        self.cycle = max(self.cycle, self.qpend[0]); self.qval()
                    return None
                if ix == 0x3C:  # MTIR
                    self.need([fs])
                    return ('vi', it, self.as_int(self.vf[fs][fsf]))
                if ix == 0x3D:  # MFIR
                    v = vi[is_]
                    val = mk('bits', v) if is_int(v) else mk('itov', v)
                    return ('vf', ft, lanes, [val] * 4)
                if ix == 0x3E:  # ILWR
                    return ('vi', it, self.as_int(self.rd(vi[is_], lanes[0])))
                if ix == 0x3F:  # ISWR
                    for l in lanes: self.wr(pc, vi[is_], l, vi[it])
                    return None
                if ix in (0x40, 0x41, 0x42, 0x43):
                    return ('vf', ft, lanes, [mk('rand')] * 4) if ix in (0x40, 0x41) else None
                if ix == 0x64:  # MFP
                    return ('vf', ft, lanes, [self.pval()] * 4)
                if ix == 0x68:
                    return ('vi', it, self.top)
                if ix == 0x69:
                    return ('vi', it, self.top)
                if ix == 0x6C:
                    self.events.append(('kick', pc, vi[is_]))
                    return None
                efu = {0x70: ('esadd', 11), 0x71: ('ersadd', 18), 0x72: ('eleng', 18), 0x73: ('erleng', 24), 0x74: ('eatanxy', 54),
                       0x75: ('eatanxz', 54), 0x76: ('esum', 12), 0x78: ('esqrt', 12), 0x79: ('ersqrt', 18), 0x7A: ('ercpr', 12),
                       0x7C: ('esin', 29), 0x7D: ('eatan', 54), 0x7E: ('eexp', 44)}
                if ix in efu:
                    self.need([fs])
                    name, lat = efu[ix]
                    if self.ppend:
                        self.cycle = max(self.cycle, self.ppend[0]); self.pval()
                    s = self.vf[fs]
                    if ix in (0x70, 0x71, 0x72, 0x73): v = mk(name, s[0], s[1], s[2])
                    elif ix == 0x74: v = mk(name, s[0], s[1])
                    elif ix == 0x75: v = mk(name, s[0], s[2])
                    elif ix == 0x76: v = mk(name, s[0], s[1], s[2], s[3])
                    else: v = mk(name, s[fsf])
                    self.ppend = (self.cycle + lat, v)
                    return None
                if ix == 0x7B:  # WAITP
                    if self.ppend:
                        self.cycle = max(self.cycle, self.ppend[0]); self.pval()
                    return None
        return ('unknown', w)


# ---- the program's work on a strip of vertices ------------------------------------------------------------------
# A program is run with VI1 = top (the header quadword, its w the count) and VI2 = out (the packet it writes);
# every word it reads from a fixed place (ILW from VI0 + n) and branches on is a selector, and it is run once for
# each combination of the selectors' values that leads through other code. What it leaves in the packet is grouped
# into vertices, and the words of a vertex in the middle are written as canonical expressions of the vertex's
# quadwords (v+0.qk.lane), of the fixed quadwords (M<n>.lane, or the names a caller gives them) and of the vector
# registers the program found (R<n>.lane).

def flat(e, op):
    """the operands of a chain of one operation"""
    out, work = [], [e]
    while work:
        x = work.pop()
        if isinstance(x, tuple) and x and x[0] == op:
            work.append(x[2]); work.append(x[1])
        else:
            out.append(x)
    return out


def offsets(e, acc, seen=None):
    """the quadwords after top an expression reads"""
    if seen is None: seen = set()
    if is_int(e) or e is None or not isinstance(e, tuple) or id(e) in seen: return acc
    seen.add(id(e))
    if e and e[0] == 'in' and e[1] == 'T':
        acc.add(e[2]); return acc
    for x in e[1:] if isinstance(e[0], str) else e:
        if isinstance(x, tuple): offsets(x, acc, seen)
    return acc


class Canon:
    """Canonical text of an expression: sums and products flattened and sorted, MAX/MINI sorted, a row of a matrix
    times a vector written as Name<first>[vector].lane(+ when the translation column is added).
    names(kind, n, lane) -> str or None names a register ('R') or a fixed quadword ('M'); stride/base/j: the
    stream's quadwords a vertex and the vertex the expression is written for (v+0); out: where the packet lies
    (its quadwords are written PKT<n>.lane)."""
    def __init__(self, stride=None, base=1, j=0, names=None, out=None):
        self.stride, self.base, self.j, self.names, self.out = stride, base, j, names, out
        self.memo = {}

    def __call__(self, e):
        if is_int(e): return hex(e)
        if e is None: return '?'
        k = id(e)
        r = self.memo.get(k)
        if r is None:
            r = self.memo[k] = self.c(e)
        return r

    def leaf(self, e):
        t = e[0]
        if t == 'r':
            n = self.names('R', e[1], e[2]) if self.names else None
            return n or f'R{e[1]}.{LANES[e[2]]}'
        if t == 'in' and e[1] == 'M':
            q, l = e[2], e[3]
            if self.out is not None and self.out <= q < self.out + 160:
                return f'PKT{q - self.out}.{LANES[l]}'
            n = self.names('M', q, l) if self.names else None
            return n or f'M{q}.{LANES[l]}'
        return None

    def matrow(self, terms):
        elems, rest = {}, []
        for x in terms:
            if isinstance(x, tuple) and x[0] == 'mul' and len(flat(x, 'mul')) == 2:
                a, b = flat(x, 'mul')
                sa, sb = self(a), self(b)
                ma = re.fullmatch(r'([A-Z]+)(\d+)\.([xyzw])', sa)
                mb = re.fullmatch(r'([A-Z]+)(\d+)\.([xyzw])', sb)
                if mb and not ma: sa, sb, ma = sb, sa, mb
                if ma and sb[-2:] in ('.x', '.y', '.z'):
                    lane = sb[-1]
                    if lane in elems: return None
                    elems[lane] = (ma.group(1), int(ma.group(2)), ma.group(3), sb[:-2])
                    continue
            rest.append(x)
        if sorted(elems) != ['x', 'y', 'z']: return None
        b0 = elems['x']
        if not all(elems[l][0] == b0[0] and elems[l][2] == b0[2] and elems[l][3] == b0[3] for l in 'yz'): return None
        if not (elems['y'][1] == b0[1] + 1 and elems['z'][1] == b0[1] + 2): return None
        name = f'{b0[0]}{b0[1]}[{b0[3]}].{b0[2]}'
        if len(rest) == 1:
            st = self(rest[0])
            if st == f'{b0[0]}{b0[1] + 3}.{b0[2]}':
                return name + '+'
            return '(' + name + ' + ' + st + ')'
        if rest: return None
        return name

    def c(self, e):
        t = e[0]
        if not isinstance(t, str):
            return '[' + ', '.join(self(x) if isinstance(x, tuple) or is_int(x) else str(x) for x in e) + ']'
        if t == 'k': return f'{e[1]:g}'
        n = self.leaf(e)
        if n: return n
        if t == 'in':
            if e[1] == 'T':
                off, l = e[2], e[3]
                if off == 0: return f'HDR.{LANES[l]}'
                if self.stride:
                    v, q = divmod(off - self.base, self.stride)
                    return f'v{v - self.j:+d}.q{q}.{LANES[l]}'
                return f'T{off}.{LANES[l]}'
            return f'{e[1]}[{self(e[2])}].{LANES[e[3]]}'
        if t == 'acc0': return f'ACC0.{LANES[e[1]]}'
        if t == 'vi': return f'VI{e[1]}'
        if t == 'add':
            terms = flat(e, 'add')
            r = self.matrow(terms)
            if r: return r
            return '(' + ' + '.join(sorted(self(x) for x in terms)) + ')'
        if t == 'mul':
            return '*'.join(sorted(self(x) for x in flat(e, 'mul')))
        if t in ('max', 'min'):
            a, b = sorted([self(e[1]), self(e[2])])
            return f'{t}({a}, {b})'
        if t == 'clipent':
            return f'clip[{self(e[1][0])}, {self(e[1][1])}, {self(e[1][2])} | {self(e[2])}]'
        if t == 'fcand':
            return f'fcand({e[1]:06X}; ' + ' ; '.join(self(x) for x in e[2]) + ')'
        return t + '(' + ', '.join(self(x) if isinstance(x, tuple) or is_int(x) else str(x) for x in e[1:]) + ')'


class Strip:
    """How a program is run: top/out (quadwords), the vertex count, fixed words (quadword, lane) -> int that are
    in the memory at the start (as integers: the output buffers' places, say), names for registers and quadwords."""
    def __init__(self, top=400, out=700, count=6, fixed=None, names=None):
        self.top, self.out, self.count = top, out, count
        self.fixed = dict(fixed or {})
        self.names = names

    def run(self, code, entry, ints, count=None):
        full = dict(self.fixed)
        full.update(ints)
        m = Machine(code, entry, top=self.top, out=self.out, count=count or self.count, ints=full)
        m.run()
        return m

    @staticmethod
    def selectors(m):
        """the words of fixed places (ILW) that a branch decided on"""
        out = []
        for ev in m.events:
            if ev[0] != 'branch?': continue
            for x in ev[3]:
                if isinstance(x, tuple) and x[0] == 'lo16' and isinstance(x[1], tuple) and x[1][0] == 'in' and x[1][1] == 'M':
                    key = (x[1][2], x[1][3])
                    if key not in out: out.append(key)
        return out

    def explore(self, code, entry, limit=12, values=(1, 4)):
        """[(selector values, machine)] for every path through other code (the plain path first)"""
        paths, todo, seen = [], [dict()], set()
        while todo and len(paths) < limit:
            ints = todo.pop(0)
            sig = tuple(sorted(ints.items()))
            if sig in seen: continue
            seen.add(sig)
            m = self.run(code, entry, ints)
            paths.append((ints, m, tuple(sorted(set(m.trace)))))
            for key in self.selectors(m):
                if key not in ints:
                    for v in values:
                        n = dict(ints); n[key] = v
                        todo.append(n)
        uniq, seen_tr = [], set()
        for ints, m, tr in paths:
            if tr in seen_tr: continue
            seen_tr.add(tr)
            uniq.append((ints, m, set(tr)))
        # (a path that only stops earlier than one with the same selectors set to other values: dropped)
        return [(a[0], a[1]) for a in uniq if not any(b is not a and set(b[0]) == set(a[0]) and a[2] < b[2] for b in uniq)]

    def vertex_outputs(self, m):
        """the packet's quadwords, and how they group into vertices (out stride, in stride, groups) if they do"""
        OUT = self.out
        words = {}
        for (q, l), v in m.mem.items():
            if OUT <= q < OUT + 160:
                words.setdefault(q, {})[l] = v
        if not words: return None
        rows = []
        for q in sorted(words):
            offs = set()
            for v in words[q].values(): offsets(v, offs)
            offs.discard(0)
            rows.append((q, max(offs) if offs else None))
        best, first_v = None, None
        starts = [OUT + 5] + [q for q, o in rows if o is not None][:8]
        for start in starts:
            for so in range(1, 9):
                groups = {}
                for q, o in rows:
                    if q < start or o is None: continue
                    g = (q - start) // so
                    groups[g] = max(groups.get(g, -1), o)
                gs = sorted(groups)
                if len(gs) < 4 or gs[0] != 0: continue
                ds = [groups[gs[i + 1]] - groups[gs[i]] for i in range(1, len(gs) - 2)]
                if len(ds) >= 2 and all(d == ds[0] and d > 0 for d in ds):
                    best, first_v = (so, ds[0], groups), start
                    break
            if best: break
        return dict(words=words, first=first_v, rows=rows, best=best)

    def summarise(self, m, ints):
        """a path as text: its selectors, the form of its strip, the words of a middle vertex, the packet's head,
        the conditions' clip and flag tests, the stores outside the packet"""
        OUT, TOP = self.out, self.top
        vo = self.vertex_outputs(m)
        res = dict(ints={f'{q}.{LANES[l]}': v for (q, l), v in sorted(ints.items())}, kicks=[], jr=[], limit=False)
        for ev in m.events:
            if ev[0] == 'kick': res['kicks'].append(ev[2] if is_int(ev[2]) else 'sym')
            if ev[0] == 'jr': res['jr'].append(ev[2] if is_int(ev[2]) else 'sym')
            if ev[0] == 'limit': res['limit'] = True
        res['pairs'] = len(m.trace)
        if not vo or not vo.get('best'):
            res['form'] = 'unknown'
            cn = Canon(names=self.names, out=OUT)
            res['out'] = {f'O{q-OUT}.{LANES[l]}': cn(v)[:3000] for q, d in sorted((vo or {}).get('words', {}).items()) for l, v in sorted(d.items())}
            return res
        so, si, groups = vo['best']
        gs = sorted(groups)
        j = gs[len(gs) // 2]
        # (vertices from top + 1 when that fits what the groups read)
        base = 1 if all((groups[g] - 1) // si == g for g in gs) else groups[gs[0]] - gs[0] * si - (si - 1)
        cn = Canon(si, base, j, self.names, OUT)
        res['form'] = dict(out_stride=so, in_stride=si, first_out=vo['first'] - OUT, in_base=base)
        q0 = vo['first'] + j * so
        res['out'] = {f'o{k}.{LANES[l]}': cn(v) for k in range(so) for l, v in sorted(vo['words'].get(q0 + k, {}).items())}
        res['head'] = {f'O{q-OUT}.{LANES[l]}': cn(v) for q in range(OUT, vo['first']) for l, v in sorted(vo['words'].get(q, {}).items())}
        atoms, done = [], set()

        def catoms(e):
            if is_int(e) or e is None or not isinstance(e, tuple) or id(e) in done: return
            done.add(id(e))
            if not isinstance(e[0], str):
                for x in e: catoms(x)
                return
            if e[0] in ('fcand', 'fceq', 'fcor'):
                ents = []
                for k, c in enumerate(reversed(e[2])):
                    bits = (e[1] >> (6 * k)) & 63
                    if not bits: continue
                    tests = ','.join(n for i, n in enumerate(('+x', '-x', '+y', '-y', '+z', '-z')) if bits >> i & 1)
                    if c[0] == 'clipent':
                        xs = cn(c[1][0])
                        # (a place on the screen: a matrix row divided by the w row)
                        xs = re.sub(r'^(\w+)\[(v[+-]\d+)\.q0\]\.x\+\*div\(1, \1\[\2\.q0\]\.w\+\)$', r'S(\2)', xs)
                        ents.append(f'{xs[:100]} vs {cn(c[2])}: {tests}')
                    else:
                        ents.append(str(c[0]) + ': ' + tests)
                a = f'{e[0]} {e[1]:06X}: ' + ' ; '.join(ents)
                if a not in atoms: atoms.append(a)
                return
            if e[0] in ('fmand', 'fmeq', 'fmor'):
                mac = e[2]
                a = f'{e[0]} {cn(e[1])}: ' + (' , '.join(cn(x)[:200] for x in mac[0]) if mac else 'None') + ' lanes ' + (str(list(mac[1])) if mac else '')
                if a not in atoms: atoms.append(a)
                return
            for x in e[1:]:
                if isinstance(x, tuple): catoms(x)
        for ev in m.events:
            if ev[0] == 'branch?':
                for x in ev[3]: catoms(x)
        for q in sorted(vo['words']):
            for l in sorted(vo['words'][q]): catoms(vo['words'][q][l])
        res['atoms'] = [a for a in atoms if 'v+0' in a or 'v' not in a][:10]
        res['stores'] = {f'M{q}.{LANES[l]}': cn(v)[:300] for (q, l), v in sorted(m.mem.items()) if q < TOP or q >= OUT + 160}
        return res

    def cycles_per_vertex(self, code, entry, ints):
        a = self.run(code, entry, ints, count=6).cycle
        b = self.run(code, entry, ints, count=12).cycle
        return (b - a) / 6.0

    def paths(self, code, entry):
        """summaries of every path, each with its cycles a vertex ('cpv')"""
        out = []
        for ints, m in self.explore(code, entry):
            s = self.summarise(m, ints)
            s['cpv'] = self.cycles_per_vertex(code, entry, ints)
            out.append(s)
        return out


def code_hash(code, entry, size=0x180):
    """FNV-1a 32 of `size` bytes of code from the entry"""
    h = 0x811C9DC5
    for i in range(size):
        h = ((h ^ code[(entry + i) & (len(code) - 1)]) * 0x01000193) & 0xFFFFFFFF
    return h


def main():
    import argparse, json
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('image', help='16 KiB image of VU1 code memory')
    ap.add_argument('--entry', type=lambda s: int(s, 0), default=0x2800)
    ap.add_argument('--select', action='append', default=[], help='q.lane=value: a fixed word at the start (selector)')
    ap.add_argument('--top', type=int, default=400)
    ap.add_argument('--out', type=int, default=700)
    ap.add_argument('--count', type=int, default=6)
    ap.add_argument('--fixed', action='append', default=[], help='q.lane=value, as --select, for the run\'s set-up')
    ap.add_argument('--all', action='store_true', help='every path (selectors explored), as JSON')
    a = ap.parse_args()
    code = open(a.image, 'rb').read()

    def words(lst):
        r = {}
        for s in lst:
            k, v = s.split('=')
            q, l = k.split('.')
            r[(int(q), LANES.index(l))] = int(v, 0)
        return r
    strip = Strip(a.top, a.out, a.count, words(a.fixed))
    if a.all:
        print(json.dumps(strip.paths(code, a.entry), indent=1))
        return 0
    ints = words(a.select)
    m = strip.run(code, a.entry, ints)
    s = strip.summarise(m, ints)
    print(f"code {code_hash(code, a.entry):08X}  form {s['form']}  kicks {s['kicks']}  pairs {s['pairs']}  "
          f"cycles a vertex {strip.cycles_per_vertex(code, a.entry, ints):g}  selectors {['%d.%s' % (q, LANES[l]) for q, l in Strip.selectors(m)]}")
    for k, v in s.get('head', {}).items(): print(f'  head {k} = {v}')
    for k, v in s['out'].items(): print(f'  {k} = {v}')
    for x in s.get('atoms', []): print(f'  test {x}')
    for k, v in s.get('stores', {}).items(): print(f'  store {k} = {v}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
